package app.unifiedslicer.halink

import app.unifiedslicer.companion.core.AccountProblem
import app.unifiedslicer.companion.core.HubSnapshot
import app.unifiedslicer.companion.core.handoff.SignInHandoff
import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.core.model.ElegooAccount
import app.unifiedslicer.companion.core.model.LanKind
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.net.defaultHttpClient
import app.unifiedslicer.companion.core.net.str
import com.google.zxing.BarcodeFormat
import com.google.zxing.qrcode.QRCodeWriter
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.awt.image.BufferedImage
import java.nio.file.Files
import java.nio.file.attribute.PosixFilePermissions

class LinkTest {
    @get:Rule val tmp = TemporaryFolder()

    private fun printer(name: String, state: PrinterState, account: String = "a", id: String = name, file: String? = null, progress: Int? = null, left: Long? = null, alert: String? = null) =
        PrinterStatus(account, id, name, "", Brand.BAMBU, "test", state, file = file, progress = progress, remainingSeconds = left, alert = alert)

    @Test fun saysWhatAPrinterDoes() {
        val p = printer("P1S", PrinterState.PRINTING, file = "cache/phone_stand.gcode.3mf", progress = 42, left = 3_900)
        assertEquals("printing phone stand, 42% done, 1 hour 5 minutes left", describe(p))
        assertEquals("P1S is printing phone stand, 42% done, 1 hour 5 minutes left.", summary(listOf(p, printer("X1", PrinterState.IDLE))))
        assertEquals("Nothing is printing.", summary(listOf(printer("X1", PrinterState.OFFLINE))))
        assertEquals("X1 has finished printing lid.", summary(listOf(printer("X1", PrinterState.FINISHED, file = "lid.gcode"))))
        assertEquals("1 minute", spokenDuration(30))
        assertTrue(summary(List(20) { p }).length <= 255)
    }

    @Test fun announcesOnlyChanges() {
        val a = Announcer()
        assertTrue(a.update(listOf(printer("P", PrinterState.FINISHED))).isEmpty())
        assertTrue(a.update(listOf(printer("P", PrinterState.PRINTING))).isEmpty())
        assertTrue(a.update(listOf(printer("P", PrinterState.OFFLINE))).isEmpty())
        assertEquals(listOf("P finished printing lid."), a.update(listOf(printer("P", PrinterState.FINISHED, file = "lid.gcode"))))
        assertTrue(a.update(listOf(printer("P", PrinterState.FINISHED))).isEmpty())
        a.update(listOf(printer("P", PrinterState.PRINTING)))
        assertEquals(1, a.update(listOf(printer("P", PrinterState.PAUSED))).size)
        a.update(listOf(printer("P", PrinterState.PRINTING)))
        a.expectPause("P")
        assertTrue(a.update(listOf(printer("P", PrinterState.PAUSED))).isEmpty())
        assertEquals(1, a.update(listOf(printer("P", PrinterState.PAUSED, alert = "Alert 1"))).size)
        assertTrue(a.update(listOf(printer("P", PrinterState.PAUSED, alert = "Alert 1"))).isEmpty())
    }

    @Test fun readableSourceWinsThenTheNetwork() {
        val cloud = printer("My CC2", PrinterState.PRINTING, "cloud", "SN")
        val lan = printer("Elegoo", PrinterState.PRINTING, "lan", "SN")
        val merged = mergePrinters(listOf(cloud, lan), setOf("lan")).single()
        assertEquals("lan", merged.accountId)
        assertEquals("My CC2", merged.name)
        assertEquals("cloud", mergePrinters(listOf(cloud, lan.copy(state = PrinterState.OFFLINE)), setOf("lan")).single().accountId)
    }

    @Test fun dropsAnElegooSignInOnlyWhenTheNetworkCoversIt() {
        val e = ElegooAccount("e", "E", accessToken = "t", userId = "u")
        val accounts = listOf(e, LanPrinter("l", "CC2", LanKind.ELEGOO_CC2, "h"))
        val cloud = printer("C", PrinterState.IDLE, "e", "SN")
        val lan = printer("L", PrinterState.IDLE, "l", "SN")
        assertEquals(listOf(e), redundantElegoo(accounts, HubSnapshot(listOf(cloud, lan), emptyMap())))
        assertTrue(redundantElegoo(accounts, HubSnapshot(listOf(cloud, lan.copy(state = PrinterState.OFFLINE)), emptyMap())).isEmpty())
        assertTrue(redundantElegoo(accounts, HubSnapshot(listOf(cloud, cloud.copy(deviceId = "SN2"), lan), emptyMap())).isEmpty())
        assertTrue(redundantElegoo(accounts, HubSnapshot(listOf(lan), emptyMap())).isEmpty())
    }

    @Test fun oldStatusIsNotTrusted() {
        val s = Staleness(1000)
        fun snap(at: Long) = HubSnapshot(listOf(printer("P", PrinterState.PRINTING)), mapOf("a" to AccountProblem("a", "down", false)), at)
        assertEquals(PrinterState.PRINTING, s.apply(snap(0)).single().state)
        assertEquals(PrinterState.UNKNOWN, s.apply(snap(1000)).single().state)
    }

    @Test fun choosesThePrinterACommandMeans() {
        val a = printer("P1S", PrinterState.PRINTING)
        val b = printer("Centauri Carbon 2", PrinterState.PRINTING)
        val c = printer("X1", PrinterState.PAUSED)
        assertEquals(a, choose(Action.PAUSE, null, listOf(a, c)).target)
        assertNull(choose(Action.PAUSE, null, listOf(a, b)).target)
        assertEquals(b, choose(Action.PAUSE, "centauri carbon", listOf(a, b)).target)
        assertEquals(c, choose(Action.RESUME, null, listOf(a, b, c)).target)
        assertNull(choose(Action.PAUSE, "ender", listOf(a, b)).target)
        assertNull(Action.of("stop"))
    }

    @Test fun discoveryOffersNoStop() {
        val all = HomeAssistant.discovery(printer("P1S", PrinterState.IDLE, id = "01P00A-1"), canPause = true)
        assertTrue("homeassistant/button/unified_slicer/01p00a_1_pause/config" in all)
        assertFalse(all.keys.any { "stop" in it })
        assertFalse(HomeAssistant.discovery(printer("P", PrinterState.IDLE), canPause = false).keys.any { "button" in it })
        assertEquals("01p00a_1", HomeAssistant.slugOf(HomeAssistant.commandTopic("01p00a_1")))
    }

    @Test fun readsACodeInsideAScreenshot() {
        val text = "unifiedslicer://signin?v=1&h=192.168.1.75&p=50000&i=AAAAAAAAAAAAAAAAAAAAAA&k=" + "A".repeat(43)
        val code = QRCodeWriter().encode(text, BarcodeFormat.QR_CODE, 300, 300)
        val shot = BufferedImage(1000, 700, BufferedImage.TYPE_INT_RGB)
        for (x in 0 until 1000) for (y in 0 until 700) shot.setRGB(x, y, 0x2D2D31)
        for (x in 0 until 300) for (y in 0 until 300) shot.setRGB(400 + x, 200 + y, if (code[x, y]) 0 else 0xFFFFFF)
        assertEquals(text, readQr(shot))
        assertNull(readQr(BufferedImage(200, 200, BufferedImage.TYPE_INT_RGB)))
    }

    @Test fun inboxTakesAPrinterAndDeletesTheFile() = runBlocking {
        val store = tmp.root.toPath().resolve("accounts.json")
        val accounts = AccountFile(store)
        val inbox = Inbox(tmp.root.toPath(), accounts, SignInHandoff(defaultHttpClient()))
        assertNull(inbox.poll())
        val drop = tmp.newFile("printer.json")
        drop.writeText("""{"kind":"ELEGOO_CC2","host":"192.168.1.50","secret":"abc"}""")
        assertTrue(inbox.poll()!!.startsWith("Added"))
        assertFalse(drop.exists())
        assertEquals("rw-------", PosixFilePermissions.toString(Files.getPosixFilePermissions(store)))
        assertEquals("192.168.1.50", (AccountFile(store).all().single() as LanPrinter).host)
        tmp.newFile("printer.json").writeText("""{"kind":"ELEGOO_CC2","host":"a/b?c"}""")
        assertTrue(inbox.poll()!!.startsWith("Failed"))
        tmp.newFile("signin.png").writeText("not a picture")
        assertTrue(inbox.poll()!!.startsWith("Failed"))
    }

    @Test fun stateCarriesTheSentence() {
        assertEquals("idle", HomeAssistant.state(printer("P", PrinterState.IDLE)).str("status"))
    }
}
