package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.core.model.SlicedFor
import app.unifiedslicer.companion.core.model.SlicedMatch
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

class SlicedForTest {
    @Test
    fun readsGcodeHeaderAndTrailingConfig() {
        assertEquals("Elegoo Centauri Carbon 2", SlicedFor.modelInGcodeText("; generated\n; printer_model = Elegoo Centauri Carbon 2\nG28\n"))
        assertNull(SlicedFor.modelInGcodeText("G28\n; printer_model =\n"))

        val big = File.createTempFile("part", ".gcode").apply { deleteOnExit() }
        big.writeText("G28\n" + "G1 X1 Y1\n".repeat(60_000) + "; CONFIG_BLOCK_START\n; printer_model = Bambu Lab X1 Carbon\n")
        assertEquals("Bambu Lab X1 Carbon", SlicedFor.read(big))
    }

    @Test
    fun readsSliced3mf() {
        val f = File.createTempFile("plate", ".3mf").apply { deleteOnExit() }
        ZipOutputStream(f.outputStream()).use { zip ->
            zip.putNextEntry(ZipEntry("Metadata/project_settings.config"))
            zip.write("""{"layer_height": "0.2", "printer_model": "Creality K1 Max"}""".toByteArray())
            zip.closeEntry()
        }
        assertEquals("Creality K1 Max", SlicedFor.read(f))
    }

    @Test
    fun tellsSliced3mfFromProject() {
        fun threeMf(vararg entries: String) = File.createTempFile("plate", ".3mf").apply {
            deleteOnExit()
            ZipOutputStream(outputStream()).use { zip -> entries.forEach { zip.putNextEntry(ZipEntry(it)); zip.closeEntry() } }
        }
        assertTrue(SlicedFor.isSliced3mf(threeMf("3D/3dmodel.model", "Metadata/plate_1.gcode", "Metadata/plate_1.gcode.md5")))
        assertFalse(SlicedFor.isSliced3mf(threeMf("3D/3dmodel.model", "Metadata/project_settings.config")))
        assertFalse(SlicedFor.isSliced3mf(File.createTempFile("broken", ".3mf").apply { deleteOnExit(); writeText("not a zip") }))
    }

    @Test
    fun matching() {
        assertEquals(SlicedMatch.MATCH, SlicedFor.match("Bambu Lab X1 Carbon", Brand.BAMBU, "X1 Carbon"))
        assertEquals(SlicedMatch.MATCH, SlicedFor.match("Elegoo Centauri Carbon 2", Brand.ELEGOO, "CC2"))
        assertEquals(SlicedMatch.MATCH, SlicedFor.match("Creality K1 Max", Brand.CREALITY, "K1 Max"))
        // Another brand is blocked.
        assertEquals(SlicedMatch.MISMATCH, SlicedFor.match("Bambu Lab X1 Carbon", Brand.ELEGOO, "CC2"))
        assertEquals(SlicedMatch.MISMATCH, SlicedFor.match("Voron 2.4 350", Brand.CREALITY, "K1 Max"))
        // Same brand, model not recognised: the user confirms.
        assertEquals(SlicedMatch.UNKNOWN, SlicedFor.match("Elegoo Centauri Carbon", Brand.ELEGOO, "12345"))
        // Klipper and OctoPrint printers can be any make.
        assertEquals(SlicedMatch.UNKNOWN, SlicedFor.match("Voron 2.4 350", Brand.KLIPPER, ""))
        assertEquals(SlicedMatch.UNKNOWN, SlicedFor.match(null, Brand.ELEGOO, "CC2"))
    }
}
