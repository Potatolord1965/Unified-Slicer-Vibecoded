package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.model.ElegooAccount
import app.unifiedslicer.companion.core.model.FilamentSlot
import app.unifiedslicer.companion.core.model.JobFilament
import app.unifiedslicer.companion.core.model.LanKind
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.Reprint
import app.unifiedslicer.companion.core.model.ReprintChoice
import app.unifiedslicer.companion.core.net.arr
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.net.str
import app.unifiedslicer.companion.core.source.RtmConnector
import app.unifiedslicer.companion.core.source.RtmSession
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.source.elegoo.ElegooCloudSource
import app.unifiedslicer.companion.core.source.lan.MoonrakerSource
import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.JsonElement
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException
import java.util.concurrent.CopyOnWriteArrayList

class ReprintTest {
    /** Elegoo's cloud and one printer behind it; [sent] is what the printer was asked. */
    private class Elegoo(
        var status: Int = 1,
        var file: String = """{"filename":"cube.gcode","colorMap":"[{\"t\":0,\"color\":\"#ff0000\",\"type\":\"PLA\"},{\"t\":1,\"color\":\"#000000\",\"type\":\"PETG\"}]"}""",
        var canvas: String = """{"canvas_list":[{"canvas_id":0,"connected":1,"tray_list":[
            {"tray_id":0,"filament_type":"PETG","filament_color":"#111111","status":1},
            {"tray_id":1,"filament_type":"PLA","filament_color":"#0000FF","status":1},
            {"tray_id":2,"filament_type":"PLA","filament_color":"#EE0000","status":1},
            {"tray_id":3,"filament_type":"PLA","filament_color":"#FF0000","status":0}]}]}""",
        var startErrors: ArrayDeque<Int> = ArrayDeque(),
    ) {
        val sent = CopyOnWriteArrayList<JsonElement>()
        val starts get() = sent.filter { it.int("method") == 1020 }.map { it.obj("params")!! }
        private val rtm = RtmConnector { _, _, _, onMessage ->
            object : RtmSession {
                override suspend fun publish(peer: String, message: String) {
                    val msg = parseJson(message)!!
                    sent += msg
                    val result = when (msg.int("method")) {
                        2005 -> """{"error_code":0,"canvas_info":$canvas}"""
                        1020 -> """{"error_code":${startErrors.removeFirstOrNull() ?: 0}}"""
                        else -> """{"error_code":0}"""
                    }
                    onMessage(peer, """{"id":${msg.int("id")},"result":$result}""")
                }
                override fun close() {}
            }
        }
        val source = ElegooCloudSource(ElegooAccount("e", "x", accessToken = "t", userId = "1"), SourceContext(fakeHttp { r ->
            val path = r.url.encodedPath
            200 to """{"code":0,"data":${when {
                path.endsWith("/event-data/page") -> """{"list":[
                    {"eventValue":"{\"task_name\":\"cube.gcode\",\"task_status\":1,\"begin_time\":1790000000,\"end_time\":1790003600}"},
                    {"eventValue":{"task_name":"part.gcode","task_status":3,"begin_time":1790010000,"end_time":1790010060}},
                    {"eventValue":"{\"task_name\":\"now.gcode\",\"task_status\":4,\"begin_time\":1790020000}"}]}"""
                path.endsWith("/report-data/list") -> """{"machine_status":[{"reportLinkKey":"status","reportValue":"$status"}]}"""
                path.endsWith("/local-file/filename") -> file
                path.endsWith("/agora-token") -> """{"agoraToken":{"userId":"7","rtmUserId":"r7","rtmToken":"tok"}}"""
                else -> error(path)
            }}}"""
        }, rtm = rtm))

        suspend fun prepare() = source.reprint("SN", source.history("SN").first { it.name == "cube.gcode" })
    }

    private fun failure(block: suspend () -> Unit): String = runBlocking {
        try { block(); throw AssertionError("expected an error") } catch (e: IOException) { e.message!! }
    }

    @Test fun elegooHistory() = runBlocking {
        val jobs = Elegoo().source.history("SN")
        assertEquals(listOf("now.gcode", "part.gcode", "cube.gcode"), jobs.map { it.name })
        assertEquals(listOf(PrinterState.PRINTING, PrinterState.FAILED, PrinterState.FINISHED), jobs.map { it.state })
        assertEquals(1790000000000L, jobs[2].startedAt)
        assertEquals(3600L, jobs[2].durationSeconds)
        assertNull(jobs[0].file) // still printing
        assertEquals("part.gcode", jobs[1].file)
    }

    @Test fun elegooStartsWithTheChosenSlots() = runBlocking {
        val e = Elegoo()
        val print = e.prepare()
        val slots = print.suggestedSlots()
        // The nearest loaded PLA, not the empty tray of the exact colour.
        assertEquals(mapOf(0 to 2, 1 to 0), slots.mapValues { it.value.trayId })
        assertTrue(e.starts.isEmpty()) // nothing starts before the user confirms
        e.source.printAgain("SN", print, ReprintChoice(slots, smoothPlate = true))
        val start = e.starts.single()
        assertEquals("cube.gcode", start.str("filename"))
        assertEquals("B", start.obj("config").str("print_layout"))
        assertEquals(listOf(Triple(0, 0, 2), Triple(1, 0, 0)),
            start.obj("config").arr("slot_map")!!.map { Triple(it.int("t"), it.int("canvas_id"), it.int("tray_id")) })
    }

    @Test fun elegooNeedsASlotForEveryFilament() {
        val e = Elegoo()
        failure { e.source.printAgain("SN", e.prepare(), ReprintChoice()) }
        val empty = runBlocking { e.prepare() }.slots.single { it.empty }
        failure { e.source.printAgain("SN", e.prepare(), ReprintChoice(mapOf(0 to empty, 1 to empty))) }
        assertTrue(e.starts.isEmpty())
        failure { Elegoo(file = """{"filename":"cube.gcode"}""").prepare() }
    }

    @Test fun elegooWithoutCanvas() = runBlocking {
        val e = Elegoo(canvas = """{"canvas_list":[]}""", startErrors = ArrayDeque(listOf(1026)))
        val print = e.prepare()
        assertTrue(print.filaments.isEmpty())
        e.source.printAgain("SN", print, ReprintChoice())
        // Refused for want of a bed mesh, so the second try levels first.
        assertEquals(listOf("false", "true"), e.starts.map { it.obj("config").str("bedlevel_force") })
        assertEquals(0, e.starts[1].obj("config").arr("slot_map")!!.size)
    }

    @Test fun elegooRefusals() {
        assertTrue(failure { Elegoo(status = 2).prepare() }.contains("busy"))
        assertTrue(failure { Elegoo(file = "null").prepare() }.contains("no longer on the printer"))
        // It started something else after the question was shown.
        val e = Elegoo()
        val print = runBlocking { e.prepare() }
        e.status = 2
        failure { e.source.printAgain("SN", print, ReprintChoice(print.suggestedSlots())) }
        assertTrue(e.starts.isEmpty())
    }

    @Test fun materials() {
        assertTrue(Reprint.sameMaterial("Elegoo PLA Matte", "PLA"))
        assertFalse(Reprint.sameMaterial("PLA-CF", "PLA"))
        assertFalse(Reprint.sameMaterial("Elegoo PLA CF", "PLA"))
        assertTrue(Reprint.sameMaterial("Elegoo PLA CF", "PLA-CF"))
        assertFalse(Reprint.sameMaterial("PETG", "PLA"))
        val print = Reprint("f", listOf(JobFilament(0, "ABS")), listOf(FilamentSlot("1", "PLA")))
        assertTrue(print.suggestedSlots().isEmpty())
    }

    @Test fun moonraker() = runBlocking {
        val asked = CopyOnWriteArrayList<String>()
        var state = "complete"
        val src = MoonrakerSource(LanPrinter("l", "Voron", LanKind.MOONRAKER, "10.0.0.5"), SourceContext(fakeHttp { r ->
            asked += r.method + " " + r.url.encodedPath + "?" + r.url.encodedQuery
            200 to if (r.url.encodedPath.endsWith("/history/list"))
                """{"result":{"jobs":[{"filename":"a/b c.gcode","status":"completed","exists":true},{"filename":"gone.gcode","status":"completed","exists":false}]}}"""
            else """{"result":{"status":{"print_stats":{"state":"$state"}}}}"""
        }))
        val jobs = src.history("d")
        assertNull(jobs[1].file)
        val print = src.reprint("d", jobs[0])
        src.printAgain("d", print, ReprintChoice())
        assertEquals("a/b c.gcode", print.file)
        assertTrue(asked.last(), asked.last().startsWith("POST /printer/print/start?filename=a"))
        state = "printing"
        val before = asked.count { it.startsWith("POST") }
        failure { src.printAgain("d", print, ReprintChoice()) }
        assertEquals(before, asked.count { it.startsWith("POST") })
    }
}
