package app.unifiedslicer.companion.core.model

import java.io.File
import java.io.RandomAccessFile
import java.util.zip.ZipFile

/** Whether a sliced file was made for a printer. */
enum class SlicedMatch {
    /** The file names this printer's model. */
    MATCH,
    /** The file was sliced for another brand of printer: sending it is blocked. */
    MISMATCH,
    /** The file or the printer does not say enough to tell: the user confirms before sending. */
    UNKNOWN,
}

/**
 * Reads which printer a sliced file was made for, from the slicer's settings inside it, and
 * compares that with a printer. Slicers in the Slic3r family (Orca, Bambu Studio, PrusaSlicer,
 * ElegooSlicer, Creality Print) write `printer_model` into G-code and into a sliced 3MF.
 */
object SlicedFor {
    private val GCODE_KEY = Regex("""^;\s*printer_model\s*=\s*(.+?)\s*$""", RegexOption.MULTILINE)
    private val JSON_KEY = Regex(""""printer_model"\s*:\s*"([^"]+)"""")

    /** Bytes read from each end of a G-code file; the settings sit in the header or the trailing config block. */
    private const val WINDOW = 256 * 1024

    /** The printer model [file] was sliced for, or null when it does not say. */
    fun read(file: File): String? = runCatching {
        if (file.name.endsWith(".3mf", ignoreCase = true)) from3mf(file) else fromGcode(file)
    }.getOrNull()?.takeIf { it.isNotBlank() }

    private fun fromGcode(file: File): String? = RandomAccessFile(file, "r").use { f ->
        val len = f.length()
        fun chunk(start: Long): String {
            val buf = ByteArray(minOf(WINDOW.toLong(), len - start).toInt())
            f.seek(start)
            f.readFully(buf)
            return String(buf, Charsets.UTF_8)
        }
        modelInGcodeText(chunk(0)) ?: if (len > WINDOW) modelInGcodeText(chunk(len - WINDOW)) else null
    }

    private fun from3mf(file: File): String? = ZipFile(file).use { zip ->
        // Orca / Bambu Studio keep the settings as JSON; PrusaSlicer as "; key = value" lines.
        zip.getEntry("Metadata/project_settings.config")?.let { e ->
            zip.getInputStream(e).use { JSON_KEY.find(it.reader().readText())?.groupValues?.get(1) }
        } ?: zip.getEntry("Metadata/Slic3r_PE.config")?.let { e ->
            zip.getInputStream(e).use { modelInGcodeText(it.reader().readText()) }
        }
    }

    /** Whether the 3MF [file] holds sliced G-code rather than only a project; false when it can't be read. */
    fun isSliced3mf(file: File): Boolean = runCatching {
        ZipFile(file).use { zip ->
            zip.entries().asSequence().any {
                it.name.startsWith("Metadata/", ignoreCase = true) && it.name.endsWith(".gcode", ignoreCase = true)
            }
        }
    }.getOrDefault(false)

    fun modelInGcodeText(text: String): String? = GCODE_KEY.find(text)?.groupValues?.get(1)?.takeIf { it.isNotBlank() }

    /** Brands whose printers only run files sliced for them; a Klipper or OctoPrint printer can be any make. */
    private val STRICT = setOf(Brand.BAMBU, Brand.ELEGOO, Brand.CREALITY, Brand.PRUSA, Brand.MARKFORGED)

    private val BRAND_WORDS = listOf(
        Brand.BAMBU to listOf("bambu lab", "bambulab", "bambu"),
        Brand.ELEGOO to listOf("elegoo"),
        Brand.CREALITY to listOf("creality"),
        Brand.PRUSA to listOf("original prusa", "prusa"),
        Brand.MARKFORGED to listOf("markforged"),
    )
    // Makes that this app has no Brand for, so a file sliced for one never matches a strict brand.
    private val OTHER_MAKES = listOf("anycubic", "voron", "snapmaker", "qidi", "flashforge", "sovol", "ratrig", "artillery", "ultimaker", "raise3d")

    fun brandOf(model: String): Brand? {
        val m = model.lowercase()
        BRAND_WORDS.forEach { (brand, words) -> if (words.any { it in m }) return brand }
        return if (OTHER_MAKES.any { it in m }) Brand.OTHER else null
    }

    private fun words(model: String): List<String> {
        var m = model.lowercase()
        BRAND_WORDS.flatMap { it.second }.forEach { m = m.replace(it, " ") }
        return m.split(Regex("[^a-z0-9]+")).filter { it.isNotEmpty() }
    }

    /** "centauri carbon 2" → "cc2": printers often report a short code. */
    private fun initials(words: List<String>) = words.joinToString("") { w -> if (w.all { it.isDigit() }) w else w.take(1) }

    fun match(fileModel: String?, printerBrand: Brand, printerModel: String): SlicedMatch {
        if (fileModel.isNullOrBlank()) return SlicedMatch.UNKNOWN
        val fileBrand = brandOf(fileModel)
        if (printerBrand in STRICT && fileBrand != null && fileBrand != printerBrand) return SlicedMatch.MISMATCH
        val f = words(fileModel)
        val p = words(printerModel)
        if (f.isEmpty() || p.isEmpty()) return SlicedMatch.UNKNOWN
        val fj = f.joinToString("")
        val pj = p.joinToString("")
        return if (fj == pj || initials(f) == pj || fj == initials(p)) SlicedMatch.MATCH else SlicedMatch.UNKNOWN
    }
}
