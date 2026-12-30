package app.unifiedslicer.companion.core.source.bambu

import app.unifiedslicer.companion.core.model.FilamentSlot
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.arr
import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.Temperature
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.long
import app.unifiedslicer.companion.core.net.mergeJson
import app.unifiedslicer.companion.core.net.num
import app.unifiedslicer.companion.core.net.str
import kotlinx.serialization.json.JsonObject

/** Bambu printers' MQTT "print" report (push_status), shared by cloud and LAN mode. */
object BambuReport {
    fun state(gcodeState: String?): PrinterState = when (gcodeState?.uppercase()) {
        "IDLE" -> PrinterState.IDLE
        "PREPARE", "SLICING", "INIT" -> PrinterState.PREPARING
        "RUNNING" -> PrinterState.PRINTING
        "PAUSE" -> PrinterState.PAUSED
        "FINISH" -> PrinterState.FINISHED
        "FAILED" -> PrinterState.FAILED
        else -> PrinterState.UNKNOWN
    }

    // stg_cur: the printer's current calibration / preparation step. 0 is plain printing, which the state says.
    private val STAGES = mapOf(
        1 to "Auto bed leveling", 2 to "Heating bed", 3 to "Vibration compensation",
        4 to "Changing filament", 5 to "Paused by G-code (M400)", 6 to "Paused: filament ran out",
        7 to "Heating nozzle", 8 to "Calibrating extrusion",
        9 to "Scanning bed surface", 10 to "Inspecting first layer", 11 to "Identifying build plate",
        12 to "Calibrating Micro Lidar", 13 to "Homing",
        14 to "Cleaning nozzle", 15 to "Checking extruder temperature", 16 to "Paused by user", 17 to "Front cover fell off",
        18 to "Calibrating Micro Lidar",
        19 to "Calibrating extrusion flow", 20 to "Nozzle temperature malfunction",
        21 to "Bed temperature malfunction", 22 to "Unloading filament", 23 to "Paused: step loss", 24 to "Loading filament",
        25 to "Calibrating motor noise", 26 to "Paused: AMS offline", 27 to "Paused: heatbreak fan too slow",
        28 to "Paused: chamber temperature problem", 29 to "Cooling chamber", 30 to "Paused by G-code",
        31 to "Motor noise demo", 32 to "Paused: nozzle clumping", 33 to "Paused: cutter error",
        34 to "Paused: first layer error", 35 to "Paused: nozzle clog",
        36 to "Measuring motion precision", 37 to "Enhancing motion precision", 38 to "Measuring motion accuracy",
        39 to "Calibrating nozzle offset", 40 to "High temperature bed leveling",
        41 to "Checking quick release lever", 42 to "Checking door and upper cover", 43 to "Calibrating laser",
        44 to "Checking platform", 45 to "Confirming BirdsEye Camera location", 46 to "Calibrating BirdsEye Camera",
        47 to "Auto bed leveling, phase 1", 48 to "Auto bed leveling, phase 2",
        49 to "Heating chamber", 50 to "Cooling bed", 51 to "Printing calibration lines",
        52 to "Checking material", 53 to "Calibrating live view camera", 54 to "Waiting for bed temperature",
        55 to "Checking material position", 56 to "Calibrating cutting module offset", 57 to "Measuring surface",
        58 to "Preconditioning for first layer", 65 to "Calibrating nozzle clumping detection",
    )

    // print_error keeps these after the user stopped a print: "The task was canceled." and "Printing was cancelled."
    private val CANCELLED = setOf(0x0300400CL, 0x0500400EL)

    /**
     * [old] updated by a new report. A push_status with "msg" 0 is a full one and replaces [old], so
     * that fields the printer no longer reports go away (as in the desktop app); others are changes.
     */
    fun merge(old: JsonObject?, print: JsonObject): JsonObject =
        if (old == null || (print.str("command") == "push_status" && print.int("msg") == 0)) print else mergeJson(old, print)

    /**
     * AMS units ("ams" → "ams"[] → "tray"[]) and the external spool ("vt_tray"). "tray_now" is the
     * loaded tray: unit * 4 + slot, 254 the external spool, 255 none. AMS HT units have ids from 128.
     */
    fun filament(print: JsonObject): List<FilamentSlot> {
        val ams = print.obj("ams")
        val now = ams.str("tray_now")?.toIntOrNull()
        val slots = mutableListOf<FilamentSlot>()
        ams.arr("ams").orEmpty().forEach { unit ->
            val id = unit.str("id")?.toIntOrNull() ?: return@forEach
            val ht = id >= 128
            val letter = if (ht) "HT${id - 127}" else ('A' + id).toString()
            val unitName = if (ht) "AMS HT" + (if (id > 128) " ${id - 127}" else "") else "AMS ${id + 1}"
            unit.arr("tray").orEmpty().forEach { tray ->
                val slot = tray.str("id")?.toIntOrNull() ?: return@forEach
                val type = tray.str("tray_type").orEmpty()
                slots += FilamentSlot(
                    label = if (ht) letter else "$letter${slot + 1}",
                    type = type.ifEmpty { "Empty" },
                    color = bambuColor(tray.str("tray_color")),
                    remainPercent = tray.int("remain")?.takeIf { it in 0..100 },
                    active = !ht && now == id * 4 + slot || ht && now == id,
                    empty = type.isEmpty(),
                    unit = unitName,
                )
            }
        }
        print.obj("vt_tray")?.let { vt ->
            val type = vt.str("tray_type").orEmpty()
            if (type.isNotEmpty() || slots.isEmpty()) slots += FilamentSlot(
                label = "Ext", type = type.ifEmpty { "Empty" }, color = bambuColor(vt.str("tray_color")),
                active = now == 254, empty = type.isEmpty(), unit = "External",
            )
        }
        return slots
    }

    /** The printer's own network address: "net" → "info"[] → "ip" (little-endian), else the one in its camera address. */
    fun address(print: JsonObject?): String? {
        val ip = print.obj("net").arr("info").orEmpty().firstNotNullOfOrNull { n -> n.long("ip")?.takeIf { it != 0L } }
        if (ip != null) return (0..3).joinToString(".") { (ip shr (it * 8) and 255).toString() }
        return print.obj("ipcam").str("rtsp_url")?.let { Regex("""^rtsps?://(?:[^@/]*@)?([^:/]+)""").find(it) }?.groupValues?.get(1)
    }

    /** "RRGGBBAA" → "#RRGGBB"; null for missing or fully transparent. */
    fun bambuColor(raw: String?): String? {
        val hex = raw?.trim()?.removePrefix("#") ?: return null
        if (hex.length < 6 || hex.take(6).any { it.digitToIntOrNull(16) == null }) return null
        if (hex.length == 8 && hex.endsWith("00")) return null
        return "#" + hex.take(6).uppercase()
    }

    fun toStatus(
        accountId: String,
        deviceId: String,
        name: String,
        model: String,
        via: String,
        print: JsonObject,
        updatedAt: Long,
    ): PrinterStatus {
        val state = state(print.str("gcode_state"))
        val printing = state.active || state == PrinterState.FINISHED
        val err = print.long("print_error")?.takeUnless { it in CANCELLED } ?: 0L
        fun temp(cur: String, target: String?) =
            print.num(cur)?.let { Temperature(it, target?.let { t -> print.num(t) }?.takeIf { t -> t > 0 }) }
        return PrinterStatus(
            accountId = accountId,
            deviceId = deviceId,
            name = name,
            model = model,
            brand = Brand.BAMBU,
            via = via,
            state = state,
            stage = print.int("stg_cur")?.let { STAGES[it] }?.takeIf { state.active },
            progress = print.int("mc_percent")?.takeIf { printing },
            remainingSeconds = print.long("mc_remaining_time")?.times(60)?.takeIf { state.active && it > 0 },
            layer = print.int("layer_num")?.takeIf { printing },
            totalLayers = print.int("total_layer_num")?.takeIf { printing && it > 0 },
            file = (print.str("subtask_name") ?: print.str("gcode_file"))?.takeIf { printing },
            nozzle = temp("nozzle_temper", "nozzle_target_temper"),
            bed = temp("bed_temper", "bed_target_temper"),
            chamber = print.num("chamber_temper")?.takeIf { it > 0 }?.let { Temperature(it) },
            light = print.arr("lights_report")?.firstOrNull { it.str("node") == "chamber_light" }?.str("mode")?.let { it != "off" },
            speedLevel = print.int("spd_lvl")?.takeIf { state.active },
            filament = filament(print),
            alert = if (err != 0L) "Error %08X".format(err) else null,
            updatedAt = updatedAt,
        )
    }
}
