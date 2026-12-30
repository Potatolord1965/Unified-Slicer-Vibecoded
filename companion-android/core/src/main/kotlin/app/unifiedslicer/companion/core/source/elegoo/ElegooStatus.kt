package app.unifiedslicer.companion.core.source.elegoo

import app.unifiedslicer.companion.core.model.FilamentSlot
import app.unifiedslicer.companion.core.net.arr
import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.Temperature
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.long
import app.unifiedslicer.companion.core.net.num
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.str
import kotlinx.serialization.json.JsonObject

/**
 * The Centauri Carbon 2 status object (method 6000/1002 on the printer, report-data in the
 * cloud): machine_status, print_status, extruder, heater_bed, ztemperature_sensor, ...
 */
object ElegooStatus {
    private val SUB_STATUS = mapOf(
        1081 to "Downloading file", 1082 to "Downloading file", 1086 to "Downloading file",
        1041 to "Heating nozzle", 1045 to "Heating nozzle", 1096 to "Heating nozzle",
        1405 to "Heating bed", 1906 to "Heating bed", 2801 to "Homing", 2802 to "Homing",
        2901 to "Auto bed leveling", 2902 to "Auto bed leveling", 2501 to "Pausing", 2502 to "Paused",
        2505 to "Paused", 2401 to "Resuming", 2402 to "Resuming", 2075 to "Printing",
        2077 to "Print finished", 2503 to "Stopping", 2504 to "Stopped",
    )
    // Between prints, but not ready for one; the state stays unknown so it isn't announced as a change.
    private const val MAKING_TIMELAPSE = 12
    private val PREPARING = setOf(1041, 1045, 1096, 1405, 1906, 2801, 2802, 2901, 2902, 1081, 1082, 1086)

    /** Says what the printer reported when the app can't map it, so it can be added. */
    fun unknownStage(status: Int?, sub: Int?): String =
        if (status == null) "The printer hasn't reported its status yet"
        else if (status == MAKING_TIMELAPSE) "Making a timelapse video"
        else "Unrecognized printer status (code $status" + (sub?.let { ", $it" } ?: "") + ")"

    fun state(status: Int?, sub: Int?): PrinterState = when (status) {
        2 -> when (sub) {
            2501, 2502, 2505 -> PrinterState.PAUSED
            2077 -> PrinterState.FINISHED
            // 2503 "Stopping" is still moving, so it counts as printing until 2504 "Stopped".
            2504 -> PrinterState.FAILED
            in PREPARING -> PrinterState.PREPARING
            else -> PrinterState.PRINTING
        }
        1 -> if (sub == 2077) PrinterState.FINISHED else PrinterState.IDLE
        0 -> PrinterState.PREPARING
        14 -> PrinterState.FAILED
        else -> PrinterState.UNKNOWN
    }

    /**
     * Canvas (multi-colour unit) trays, as in elegoo-link's handleCanvasStatus: canvas_list[] with
     * tray_list[] {tray_id, filament_type, filament_color, status}; active_canvas_id/active_tray_id.
     */
    fun canvas(ci: JsonObject?): List<FilamentSlot> {
        if (ci == null) return emptyList()
        val activeCanvas = ci.int("active_canvas_id")
        val activeTray = ci.int("active_tray_id")
        val many = (ci.arr("canvas_list")?.size ?: 0) > 1
        return ci.arr("canvas_list").orEmpty().flatMap { canvas ->
            val id = canvas.int("canvas_id") ?: 0
            if (canvas.int("connected") == 0) return@flatMap emptyList()
            canvas.arr("tray_list").orEmpty().mapNotNull { tray ->
                val trayId = tray.int("tray_id") ?: return@mapNotNull null
                val type = tray.str("filament_type").orEmpty()
                FilamentSlot(
                    label = (if (many) "${id + 1}-" else "") + (trayId + 1),
                    type = type.ifEmpty { "Empty" },
                    color = tray.str("filament_color")?.let { c -> if (c.startsWith("#")) c.uppercase() else "#" + c.uppercase() }?.takeIf { it.length == 7 },
                    active = id == activeCanvas && trayId == activeTray,
                    empty = type.isEmpty() || tray.int("status") == 0,
                    unit = if (many) "Canvas ${id + 1}" else "Canvas",
                    canvasId = id,
                    trayId = trayId,
                )
            }
        }
    }

    fun toStatus(
        accountId: String,
        deviceId: String,
        name: String,
        model: String,
        via: String,
        s: JsonObject,
        updatedAt: Long,
    ): PrinterStatus {
        val ms = s.obj("machine_status")
        val ps = s.obj("print_status")
        val sub = ms.int("sub_status")
        val state = state(ms.int("status"), sub)
        val printing = state.active || state == PrinterState.FINISHED
        fun temp(group: String) = s.obj(group)?.let { g ->
            g.num("temperature")?.let { Temperature(it, g.num("target")?.takeIf { t -> t > 0 }) }
        }
        val alert = ms.int("exception_status")?.takeIf { it != 0 }
        return PrinterStatus(
            accountId = accountId,
            deviceId = deviceId,
            name = name,
            model = model,
            brand = Brand.ELEGOO,
            via = via,
            state = state,
            stage = when {
                state == PrinterState.UNKNOWN -> unknownStage(ms.int("status"), sub)
                state.active -> sub?.let { SUB_STATUS[it] }
                else -> null
            },
            progress = ms.int("progress")?.takeIf { printing },
            remainingSeconds = ps.long("remaining_time_sec")?.takeIf { state.active && it > 0 },
            layer = ps.int("current_layer")?.takeIf { printing },
            totalLayers = ps.int("total_layer")?.takeIf { printing && it > 0 },
            file = ps.str("filename")?.takeIf { printing },
            nozzle = temp("extruder"),
            bed = temp("heater_bed"),
            chamber = temp("ztemperature_sensor"),
            alert = alert?.let { "Alert $it" },
            filament = canvas(s.obj("canvas_info")),
            updatedAt = updatedAt,
        )
    }
}
