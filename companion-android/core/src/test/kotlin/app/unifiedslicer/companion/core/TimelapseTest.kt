package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.model.BambuAccount
import app.unifiedslicer.companion.core.model.LanKind
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.net.AuthException
import app.unifiedslicer.companion.core.net.defaultHttpClient
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.source.bambu.BambuCloudSource
import app.unifiedslicer.companion.core.source.bambu.BambuReport
import app.unifiedslicer.companion.core.source.bambu.BambuTimelapses
import app.unifiedslicer.companion.core.source.elegoo.ElegooTimelapses
import app.unifiedslicer.companion.core.source.lan.MoonrakerSource
import app.unifiedslicer.companion.core.source.lan.OctoPrintSource
import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.JsonObject
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import okio.Buffer
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.IOException
import java.time.LocalDateTime
import java.time.ZoneId

class TimelapseTest {
    @get:Rule val tmp = TemporaryFolder()
    private val video = ByteArray(300_000) { (it * 7).toByte() }
    private val listing = listOf(
        "drwxr-xr-x    2 0 0     4096 Dec 01 18:30 thumbnail",
        "-rw-r--r--    1 0 0   300000 Dec 01 18:30 video_2026-12-01_18-30-05.mp4",
        "-rw-rw-rw-   1 root  root    1234 Jan 02 2026 video_2026-01-02_03-04-05.avi",
        "-rw-r--r--    1 0 0       12 Dec 01 18:30 notes.txt",
    )

    private fun obj(json: String) = parseJson(json) as JsonObject
    private suspend fun errorOf(block: suspend () -> Unit): IOException =
        try { block(); throw AssertionError("expected an error") } catch (e: IOException) { e }

    @Test fun bambuListing() {
        val found = BambuTimelapses.parseListing(listing)
        assertEquals(listOf("video_2026-12-01_18-30-05.mp4", "video_2026-01-02_03-04-05.avi"), found.map { it.fileName })
        assertEquals(300_000L, found[0].sizeBytes)
        val at = LocalDateTime.of(2026, 12, 1, 18, 30, 5).atZone(ZoneId.systemDefault()).toInstant().toEpochMilli()
        assertEquals(at, found[0].recordedAt)
    }

    @Test fun bambuAddress() {
        // 192.168.1.42, lowest byte first; an unused second interface reports 0.
        val ip = 192L or (168L shl 8) or (1L shl 16) or (42L shl 24)
        assertEquals("192.168.1.42", BambuReport.address(obj("""{"net":{"info":[{"ip":0},{"ip":$ip}]}}""")))
        assertEquals("192.168.1.42", BambuReport.address(obj("""{"net":{"info":[{"ip":${ip.toInt()}}]}}"""))) // as a signed number
        assertEquals("10.0.0.7", BambuReport.address(obj("""{"ipcam":{"rtsp_url":"rtsps://10.0.0.7/streaming/live/1"}}""")))
        assertNull(BambuReport.address(obj("""{"ipcam":{"rtsp_url":"disable"}}""")))
        assertNull(BambuReport.address(null))
    }

    @Test fun bambuStorage() = runBlocking<Unit> {
        FakeFtps(tmp.root, "12345678", listing, mapOf("/timelapse/video_2026-12-01_18-30-05.mp4" to video)).use { ftp ->
            val storage = BambuTimelapses("127.0.0.1", "12345678", "S1", ftp.port, ftp.clientSockets)
            val target = tmp.newFile()
            var percent = 0
            storage.download(storage.list().first(), target) { p, _ -> percent = p ?: percent }
            assertArrayEquals(video, target.readBytes())
            assertEquals(100, percent)
            assertTrue(errorOf { BambuTimelapses("127.0.0.1", "wrong", "S1", ftp.port, ftp.clientSockets).list() } is AuthException)
            // Not Bambu Lab's certificate: the access code must not be sent.
            ftp.commands.clear()
            val refused = errorOf { BambuTimelapses("127.0.0.1", "12345678", "S1", ftp.port).list() }
            assertEquals("The printer's certificate isn't from Bambu Lab", refused.message)
            assertTrue(ftp.commands.isEmpty())
            // Cut off half-way: an error, not a broken video.
            ftp.cutAfter = 1000
            errorOf { storage.download(storage.list().first(), tmp.newFile()) { _, _ -> } }
        }
    }

    @Test fun bambuCloudNeedsAnAddress() = runBlocking<Unit> {
        val devices = """{"devices":[{"dev_id":"A","online":true,"dev_access_code":"12345678"},{"dev_id":"B","online":false}]}"""
        FakeBroker { topic, _ -> send(topic.replace("request", "report"), """{"print":{"command":"push_status","msg":0,"gcode_state":"IDLE"}}""") }.use { broker ->
            val src = BambuCloudSource(BambuAccount("b", "x", accessToken = "t", uid = "1"), SourceContext(fakeHttp { 200 to devices }), broker.uri)
            assertTrue(errorOf { src.timelapses("A") }.message!!.startsWith("The printer hasn't reported its network address"))
            assertEquals("The printer is offline", errorOf { src.timelapses("B") }.message)
            src.close()
        }
    }

    @Test fun elegooHistory() {
        val list = ElegooTimelapses.parse(obj(
            """{"id":1,"method":1036,"result":{"error_code":0,"history_task_list":[
                {"task_id":"a","task_name":"none.gcode","begin_time":1,"time_lapse_video_status":0,"time_lapse_video_url":""},
                {"task_id":"b","task_name":"pics.gcode","begin_time":2,"time_lapse_video_status":1,"time_lapse_video_url":"picture/pics20260102"},
                {"task_id":"c","task_name":"done.gcode","begin_time":3,"time_lapse_video_status":2,"time_lapse_video_url":"video/done.mp4","time_lapse_video_size":99,"time_lapse_video_duration":12},
                {"task_id":"d","task_name":"bad.gcode","begin_time":4,"time_lapse_video_status":3,"time_lapse_video_url":""}]}}"""
        ))
        assertEquals(listOf("d", "c", "b"), list.map { it.taskId })
        assertTrue(list[0].failed)
        val (done, pics) = list.drop(1).map { it.video }
        assertEquals(listOf("video/done.mp4", "done", "done.mp4"), listOf(done.id, done.title, done.fileName))
        assertEquals(99L, done.sizeBytes)
        assertEquals(12L, done.durationSeconds)
        assertTrue(pics.needsRender && !done.needsRender)
    }

    @Test fun klipperAndOctoPrint() = runBlocking<Unit> {
        MockWebServer().use { web ->
            web.start()
            fun printer(kind: LanKind) = LanPrinter("1", "p", kind, "127.0.0.1:${web.port}", secret = "key")
            val ctx = SourceContext(defaultHttpClient())
            val target = File(tmp.root, "out.mp4")

            val klipper = MoonrakerSource(printer(LanKind.MOONRAKER), ctx)
            web.enqueue(MockResponse().setBody("""{"result":[{"path":"timelapse a.mp4","size":300000,"modified":1700000000.5},{"path":"timelapse a.jpg","size":1,"modified":1}]}"""))
            web.enqueue(MockResponse().setBody(Buffer().write(video)))
            val found = klipper.timelapses("1").single()
            assertEquals(1700000000500L, found.recordedAt)
            klipper.downloadTimelapse("1", found, target) { _, _ -> }
            assertArrayEquals(video, target.readBytes())
            assertEquals("/server/files/list?root=timelapse", web.takeRequest().path)
            assertEquals("/server/files/timelapse/timelapse%20a.mp4", web.takeRequest().path)
            web.enqueue(MockResponse().setResponseCode(400)) // no timelapse add-on
            assertTrue(klipper.timelapses("1").isEmpty())
            web.takeRequest()

            val octo = OctoPrintSource(printer(LanKind.OCTOPRINT), ctx)
            web.enqueue(MockResponse().setBody("""{"files":[{"name":"b.mp4","bytes":300000,"timestamp":1700000000,"url":"/downloads/timelapse/b.mp4"}]}"""))
            web.enqueue(MockResponse().setBody(Buffer().write(video)))
            octo.downloadTimelapse("1", octo.timelapses("1").single(), target) { _, _ -> }
            assertArrayEquals(video, target.readBytes())
            web.takeRequest()
            val download = web.takeRequest()
            assertEquals("/downloads/timelapse/b.mp4", download.path)
            assertEquals("key", download.getHeader("X-Api-Key"))
        }
    }
}
