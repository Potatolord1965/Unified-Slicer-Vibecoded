package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.core.model.FilamentSlot
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.Temperature
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class ShownPrinterTest {
    private fun printer(account: String) = PrinterStatus(account, "1", "Printer $account", brand = Brand.BAMBU, via = "Cloud", state = PrinterState.PRINTING)
    private val a = printer("a")
    private val b = printer("b")
    private val last = ShownPrinter(a, 100)
    private val aFailed = mapOf("a" to AccountProblem("a", "Timed out", false))

    @Test
    fun survivesSaving() {
        val shown = ShownPrinter(
            a.copy(progress = 42, remainingSeconds = 600, file = "cube.3mf", nozzle = Temperature(220.0, 220.0), filament = listOf(FilamentSlot("A1", "PLA"))),
            100,
        )
        assertEquals(shown, ShownPrinter.fromJson(shown.toJson()))
        assertNull(ShownPrinter.fromJson(null))
        assertNull(ShownPrinter.fromJson("{}"))
    }

    @Test
    fun showsTheNewestStatus() {
        assertEquals(ShownPrinter(b, 200), nextShown(last, HubSnapshot(listOf(b), emptyMap(), 200), b, emptyList()))
        assertEquals(ShownPrinter(a, 200), nextShown(null, HubSnapshot(listOf(a), emptyMap(), 200), a, emptyList()))
    }

    @Test
    fun staysWhenItsAccountCouldNotBeRead() {
        assertEquals(last, nextShown(last, HubSnapshot(emptyList(), aFailed, 200), null, emptyList()))
        assertEquals(last, nextShown(last, HubSnapshot(listOf(b), aFailed, 200), b, emptyList()))
        // The hub repeats the old status: the time must not become new.
        assertEquals(last, nextShown(last, HubSnapshot(listOf(a), aFailed, 200), a, emptyList()))
        // Not for ever, while another printer can be read.
        val later = 100 + 41 * 60 * 1000L
        assertEquals(ShownPrinter(b, later), nextShown(last, HubSnapshot(listOf(b), aFailed, later), b, emptyList()))
        // Pinning another printer moves the widget to it.
        assertEquals(ShownPrinter(b, 200), nextShown(last, HubSnapshot(listOf(b), aFailed, 200), b, listOf(b.key)))
    }

    @Test
    fun goesWithARemovedAccount() {
        assertNull(nextShown(last, HubSnapshot(emptyList(), emptyMap(), 200), null, emptyList()))
    }
}
