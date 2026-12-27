package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.source.elegoo.SdcpStatus
import kotlinx.serialization.json.JsonObject
import org.junit.Test
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull

class SdcpStatusTest {
    private fun status(json: String) = parseJson(json) as JsonObject

    @Test
    fun statesFollowTheDesktopMapping() {
        assertEquals(PrinterState.IDLE, SdcpStatus.state(status("""{"CurrentStatus":[0],"PrintInfo":{"Status":0}}""")))
        assertEquals(PrinterState.PRINTING, SdcpStatus.state(status("""{"CurrentStatus":[1],"PrintInfo":{"Status":3}}""")))
        assertEquals(PrinterState.PAUSED, SdcpStatus.state(status("""{"CurrentStatus":[1],"PrintInfo":{"Status":6}}""")))
        assertEquals(PrinterState.FINISHED, SdcpStatus.state(status("""{"CurrentStatus":[0],"PrintInfo":{"Status":9}}""")))
        assertEquals(PrinterState.FAILED, SdcpStatus.state(status("""{"CurrentStatus":[0],"PrintInfo":{"Status":8}}""")))
        // Transferring a file.
        assertEquals(PrinterState.PREPARING, SdcpStatus.state(status("""{"CurrentStatus":[2],"PrintInfo":{"Status":0}}""")))
    }

    @Test
    fun centauriCarbonPrint() {
        val s = status(
            """{"CurrentStatus":[1],"TempOfNozzle":215.4,"TempTargetNozzle":220,"TempOfHotbed":59.8,"TempTargetHotbed":60,
               "TempOfBox":28,"TempTargetBox":0,
               "PrintInfo":{"Status":13,"CurrentLayer":12,"TotalLayer":100,"CurrentTicks":600,"TotalTicks":3600,"Filename":"cube.gcode","Progress":12}}""",
        )
        val p = SdcpStatus.toStatus("a", "10.0.0.5", "CC", "Centauri Carbon", s, 1L)
        assertEquals(PrinterState.PRINTING, p.state)
        assertEquals(12, p.progress)
        assertEquals(3000L, p.remainingSeconds)
        assertEquals(220.0, p.nozzle?.target)
        assertEquals(60.0, p.bed?.target)
        assertNull(p.chamber?.target)
        assertEquals("cube.gcode", p.file)
    }

    @Test
    fun resinPrintCountsMilliseconds() {
        val s = status(
            """{"CurrentStatus":[1],"PrintInfo":{"Status":3,"CurrentLayer":50,"TotalLayer":200,"CurrentTicks":600000,"TotalTicks":2400000,"Filename":"mini.goo"}}""",
        )
        val p = SdcpStatus.toStatus("a", "10.0.0.6", "S4", "Saturn 4 Ultra", s, 1L)
        assertEquals(25, p.progress)
        assertEquals(1800L, p.remainingSeconds)
        assertNull(p.nozzle)
    }
}
