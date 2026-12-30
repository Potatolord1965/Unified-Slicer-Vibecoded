package app.unifiedslicer.companion.core.source.elegoo

import app.unifiedslicer.companion.core.model.FilamentSlot
import app.unifiedslicer.companion.core.model.JobFilament
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.Reprint
import app.unifiedslicer.companion.core.model.ReprintChoice
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.long
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.net.str
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.addJsonObject
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import kotlinx.serialization.json.putJsonArray
import kotlinx.serialization.json.putJsonObject
import java.io.IOException

/**
 * Print jobs of a Centauri Carbon 2: its history and starting a file it has, the same over the
 * cloud and the local network, as on Elegoo's own printer page.
 */
internal object ElegooJobs {
    /** The cloud sends some objects and lists as a string of JSON. */
    fun unpack(e: JsonElement?): JsonElement? = if (e is JsonPrimitive && e.isString) parseJson(e.content) else e

    /** Tasks are {task_name, task_status, begin_time, end_time}: status 1 completed, 2 and 3 stopped, 4 printing, 5 paused. */
    fun history(tasks: List<JsonElement>): List<PastPrint> = tasks.mapNotNull { t ->
        val name = t.str("task_name") ?: return@mapNotNull null
        val status = t.int("task_status")
        val begin = t.long("begin_time")?.takeIf { it > 0 }
        val end = t.long("end_time")?.takeIf { it > 0 }
        PastPrint(
            name = name.substringAfterLast('/'),
            state = when (status) {
                1 -> PrinterState.FINISHED
                2, 3 -> PrinterState.FAILED
                4 -> PrinterState.PRINTING
                5 -> PrinterState.PAUSED
                else -> PrinterState.UNKNOWN
            },
            startedAt = begin?.let { it * 1000 },
            durationSeconds = if (begin != null && end != null) (end - begin).takeIf { it > 0 } else null,
            note = when (status) { 2, 3 -> "Stopped"; 5 -> "Paused"; else -> null },
            file = name.takeIf { status != 4 && status != 5 },
        )
    }.sortedByDescending { it.startedAt ?: 0 }

    /** [colorMap] is the file's filaments, [{t, color, type or name}]. */
    fun reprint(file: String, colorMap: JsonElement?, canvasInfo: JsonObject?): Reprint {
        val slots = ElegooStatus.canvas(canvasInfo)
        if (slots.isEmpty()) return Reprint(file, choosePlate = true)
        val filaments = (colorMap as? JsonArray).orEmpty().mapNotNull { c ->
            val tool = c.int("t")?.takeIf { it >= 0 } ?: return@mapNotNull null
            JobFilament(tool, c.str("type") ?: c.str("name").orEmpty(), c.str("color")?.let { "#" + it.removePrefix("#").uppercase() })
        }.distinctBy { it.tool }
        // Without a slot for each filament the printer picks one itself, which can be the wrong material.
        if (filaments.isEmpty()) throw IOException("The printer doesn't say which filaments this file uses. Start it from the printer's screen.")
        return Reprint(file, filaments, slots, choosePlate = true)
    }

    suspend fun start(print: Reprint, choice: ReprintChoice, send: suspend (Int, JsonObject) -> Unit) {
        print.filaments.forEach { f ->
            if (choice.slots[f.tool].let { it == null || it.empty || it.canvasId == null || it.trayId == null })
                throw IOException("Choose a loaded Canvas slot for every filament.")
        }
        start(print.file, print.filaments.associate { it.tool to choice.slots.getValue(it.tool) }, choice.smoothPlate, send)
    }

    /** Starts [file], which is on the printer. */
    suspend fun start(
        file: String,
        slots: Map<Int, FilamentSlot> = emptyMap(),
        smoothPlate: Boolean = false,
        send: suspend (Int, JsonObject) -> Unit,
    ) {
        fun params(level: Boolean) = buildJsonObject {
            put("storage_media", "local")
            put("filename", file)
            putJsonObject("config") {
                put("delay_video", false)
                put("printer_check", true)
                put("print_layout", if (smoothPlate) "B" else "A")
                put("bedlevel_force", level)
                putJsonArray("slot_map") {
                    slots.forEach { (tool, slot) -> addJsonObject { put("t", tool); put("canvas_id", slot.canvasId); put("tray_id", slot.trayId) } }
                }
            }
        }
        try {
            try {
                send(ElegooPrinterChannel.M_START_PRINT, params(false))
            } catch (e: ElegooPrinterError) {
                if (e.code != 1026) throw e // no bed mesh saved yet: level first
                send(ElegooPrinterChannel.M_START_PRINT, params(true))
            }
        } catch (e: ElegooNoAnswer) {
            throw IOException("Sent, but the printer didn't confirm it. Check the printer before trying again.")
        }
    }
}
