package app.unifiedslicer.companion.core.model

import kotlinx.serialization.Serializable

@Serializable
enum class PrinterState(val label: String, val active: Boolean) {
    OFFLINE("Offline", false),
    IDLE("Idle", false),
    PREPARING("Preparing", true),
    PRINTING("Printing", true),
    PAUSED("Paused", true),
    FINISHED("Finished", false),
    FAILED("Failed", false),
    UNKNOWN("Unknown", false),
    ;

    /**
     * Known to be between prints, so it takes moves and new prints. Never true for [UNKNOWN] or
     * [OFFLINE]: a printer whose state isn't known may be printing. Sources map states they don't
     * recognise to [UNKNOWN], and a print that is still winding down or waiting for the user to an
     * active state, so [FAILED] only means "stopped".
     */
    val ready: Boolean get() = this == IDLE || this == FINISHED || this == FAILED
}

@Serializable
data class Temperature(val current: Double, val target: Double? = null)

/** One printer's last known state, as shown in the app. */
@Serializable
data class PrinterStatus(
    val accountId: String,
    val deviceId: String,
    val name: String,
    val model: String = "",
    val brand: Brand,
    /** Where the data comes from, e.g. "Bambu Cloud" or "LAN". */
    val via: String,
    val state: PrinterState,
    /** Finer stage reported by the printer, e.g. "Heating bed". */
    val stage: String? = null,
    val progress: Int? = null,
    val remainingSeconds: Long? = null,
    val layer: Int? = null,
    val totalLayers: Int? = null,
    val file: String? = null,
    val nozzle: Temperature? = null,
    val bed: Temperature? = null,
    val chamber: Temperature? = null,
    /** Printer-side alert, e.g. an error code. */
    val alert: String? = null,
    /** Chamber light, where the printer reports it. */
    val light: Boolean? = null,
    /** Bambu speed level 1..4. */
    val speedLevel: Int? = null,
    /** Loaded filament: AMS / Canvas slots and the external spool, where the printer reports them. */
    val filament: List<FilamentSlot> = emptyList(),
    val updatedAt: Long = System.currentTimeMillis(),
) {
    val key: String get() = "$accountId/$deviceId"
}

/**
 * One filament slot. [label] is what the maker's app shows ("A1", "Ext"), [color] is "#RRGGBB"
 * or null when unknown, [remainPercent] is null when the printer does not measure it.
 */
@Serializable
data class FilamentSlot(
    val label: String,
    val type: String,
    val color: String? = null,
    val remainPercent: Int? = null,
    val active: Boolean = false,
    /** Empty slot: no spool loaded. */
    val empty: Boolean = false,
    /** The unit the slot belongs to, e.g. "AMS 1", "AMS HT" or "External"; slots are grouped by it. */
    val unit: String = "",
    /** Elegoo Canvas: the unit and tray a print names to draw from this slot. */
    val canvasId: Int? = null,
    val trayId: Int? = null,
)

/** A file stored on the printer (or its host), which can be printed again. */
data class PrinterFile(
    /** What the printer needs to print it, e.g. "folder/part.gcode". */
    val path: String,
    val name: String = path.substringAfterLast('/'),
    val sizeBytes: Long? = null,
    /** Epoch milliseconds. */
    val modifiedAt: Long? = null,
)

/** One finished, failed or cancelled print from the printer's history. */
data class PastPrint(
    val name: String,
    val state: PrinterState,
    /** Epoch milliseconds. */
    val startedAt: Long? = null,
    val durationSeconds: Long? = null,
    /** Shown instead of the state when the service has its own word for it. */
    val note: String? = null,
    /** The printer's own file to start this print again with; null when it can't be from this app. */
    val file: String? = null,
)

/** A filament a print file asks for. [tool] is its number in the file, [color] is "#RRGGBB". */
data class JobFilament(val tool: Int, val type: String, val color: String? = null)

/** A past print that is ready to start again, with what the user still has to choose. */
data class Reprint(
    /** The file on the printer. */
    val file: String,
    /** Filaments that each need one of [slots]; empty when the printer has no slots to choose from. */
    val filaments: List<JobFilament> = emptyList(),
    val slots: List<FilamentSlot> = emptyList(),
    /** The printer has to be told which side of the build plate is up. */
    val choosePlate: Boolean = false,
) {
    /** For every filament the loaded slot of the same material with the nearest colour, where there is one. */
    fun suggestedSlots(): Map<Int, FilamentSlot> = filaments.mapNotNull { f ->
        slots.filter { !it.empty && sameMaterial(f.type, it.type) }
            .minByOrNull { colorDistance(f.color, it.color) }?.let { f.tool to it }
    }.toMap()

    companion object {
        /** Whether [wanted] ("PLA", or a product name such as "Elegoo PLA Matte") is the material [loaded] ("PLA"). */
        fun sameMaterial(wanted: String, loaded: String): Boolean {
            // "PLA CF" and "PLA-CF" are one material, and not PLA.
            fun words(s: String) = s.uppercase().replace(Regex("""[\s_-]+(CF|GF)\b"""), "-$1").split(Regex("\\s+")).filter { it.isNotEmpty() }
            val w = words(loaded)
            return w.isNotEmpty() && words(wanted).containsAll(w)
        }

        private fun colorDistance(a: String?, b: String?): Int {
            fun rgb(s: String?) = s?.removePrefix("#")?.takeIf { it.length == 6 }?.toIntOrNull(16)
            val x = rgb(a) ?: return Int.MAX_VALUE
            val y = rgb(b) ?: return Int.MAX_VALUE
            return listOf(16, 8, 0).sumOf { s -> ((x shr s and 255) - (y shr s and 255)).let { it * it } }
        }
    }
}

/** What the user chose for a [Reprint]. */
data class ReprintChoice(
    /** The slot for each [JobFilament.tool]. */
    val slots: Map<Int, FilamentSlot> = emptyMap(),
    /** The smooth side of the build plate is up rather than the textured one. */
    val smoothPlate: Boolean = false,
)

/** A timelapse video kept by the printer. */
data class Timelapse(
    /** What the source needs to find it again, e.g. its path on the printer. */
    val id: String,
    /** With its extension, e.g. "video_2026-12-01_18-30-05.mp4". */
    val fileName: String,
    /** Shown instead of the date when the printer names the print. */
    val title: String? = null,
    val sizeBytes: Long? = null,
    /** Epoch milliseconds. */
    val recordedAt: Long? = null,
    val durationSeconds: Long? = null,
    /** The printer has only the pictures so far and makes the video when asked for it. */
    val needsRender: Boolean = false,
    /** The print it belongs to, where the printer keeps track. */
    val taskId: String? = null,
)
