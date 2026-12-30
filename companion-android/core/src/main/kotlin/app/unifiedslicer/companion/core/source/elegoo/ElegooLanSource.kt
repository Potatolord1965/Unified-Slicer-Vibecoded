package app.unifiedslicer.companion.core.source.elegoo

import app.unifiedslicer.companion.core.source.Controllable
import app.unifiedslicer.companion.core.source.HistoryCapable
import app.unifiedslicer.companion.core.source.ReprintCapable
import app.unifiedslicer.companion.core.source.requireReady
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.Reprint
import app.unifiedslicer.companion.core.model.ReprintChoice
import app.unifiedslicer.companion.core.net.arr
import app.unifiedslicer.companion.core.source.PrinterCommand
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicInteger
import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.Timelapse
import app.unifiedslicer.companion.core.net.AuthException
import app.unifiedslicer.companion.core.net.HttpException
import app.unifiedslicer.companion.core.net.MqttLink
import app.unifiedslicer.companion.core.net.bareHost
import app.unifiedslicer.companion.core.net.el
import app.unifiedslicer.companion.core.net.fetchJson
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.mergeJson
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.net.str
import app.unifiedslicer.companion.core.net.download
import app.unifiedslicer.companion.core.net.fetchText
import app.unifiedslicer.companion.core.net.fileBody
import app.unifiedslicer.companion.core.net.forUploads
import app.unifiedslicer.companion.core.net.md5
import app.unifiedslicer.companion.core.net.toHex
import app.unifiedslicer.companion.core.source.PrintCapable
import app.unifiedslicer.companion.core.source.PrintJob
import app.unifiedslicer.companion.core.source.PrinterSource
import app.unifiedslicer.companion.core.source.SendProgress
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.delay
import kotlinx.coroutines.withTimeoutOrNull
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.source.TimelapseCapable
import app.unifiedslicer.companion.core.source.awaitCondition
import kotlinx.serialization.json.JsonObject
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.Request
import java.io.File
import java.io.IOException
import kotlin.random.Random

/**
 * Elegoo Centauri Carbon 2 on the local network, as in elegoo-link and the desktop plug-in
 * elegoo_cc2_lan.py: serial from http://<ip>/system/info, then MQTT on port 1883 (user "elegoo",
 * password = access code), register, request the full status (1002) and merge 6000 pushes.
 */
class ElegooLanSource(override val account: LanPrinter, private val ctx: SourceContext) : PrinterSource, PrintCapable, Controllable, HistoryCapable, ReprintCapable, TimelapseCapable {
    private val host = bareHost(account.host)
    private val code = account.secret.ifEmpty { DEFAULT_ACCESS_CODE }
    private val clientId = "1_PC_" + Random.nextInt(1000, 10000)
    private val requestId = clientId + "_req"
    private var serial = account.serial
    private var link: MqttLink? = null
    @Volatile private var status: JsonObject? = null
    @Volatile private var statusAt = 0L

    override suspend fun refresh(): List<PrinterStatus> {
        try {
            if (serial.isEmpty()) serial = fetchSerial()
            val l = link ?: createLink().also { link = it }
            if (!l.isConnected) {
                status = null // from before the connection was lost
                l.ensureConnected()
                awaitCondition(8_000) { status != null }
            }
        } catch (e: AuthException) {
            throw e
        } catch (e: IOException) {
            return listOf(offline())
        }
        val s = status ?: return listOf(offline().copy(state = PrinterState.UNKNOWN))
        return listOf(ElegooStatus.toStatus(account.id, deviceId(), account.label, "Centauri Carbon 2", VIA, s, statusAt))
    }

    /** Upload in 1 MB chunks to http://<ip>/upload, then start it with request 1020. */
    override suspend fun print(deviceId: String, job: PrintJob, progress: SendProgress) {
        progress.update(0, "Connecting to the printer…")
        refresh()
        val l = link?.takeIf { it.isConnected } ?: throw IOException("The printer is not reachable on this network")
        if (status.obj("machine_status").int("status") == 2) throw IOException("The printer is busy with another print")

        progress.update(0, "Uploading to the printer…")
        val size = job.file.length()
        val digest = md5(job.file).toHex()
        val http = ctx.http.forUploads()
        var offset = 0L
        while (offset < size) {
            val len = minOf(CHUNK, size - offset)
            val reply = parseJson(http.fetchText(
                Request.Builder().url("http://$host/upload")
                    .header("Content-Range", "bytes $offset-${offset + len - 1}/$size")
                    .header("X-File-Name", job.name)
                    .header("X-File-MD5", digest)
                    .header("X-Token", code)
                    .put(fileBody(job.file, offset = offset, length = len))
                    .build()
            ).ifEmpty { "{}" })
            val err = reply.int("error_code") ?: 0
            if (err != 0) throw IOException("The printer refused the upload (error $err)")
            offset += len
            progress.update((offset * 100 / size.coerceAtLeast(1)).toInt(), null)
        }

        progress.update(100, "Starting the print…")
        ElegooJobs.start(job.name) { method, params -> request(l, method, params) }
        progress.update(100, "Print started")
    }

    override suspend fun control(deviceId: String, command: PrinterCommand) {
        val (method, params) = elegooRequest(command)
        request(connected(), method, params)
    }

    private suspend fun connected(): MqttLink {
        refresh()
        return link?.takeIf { it.isConnected } ?: throw IOException("The printer is not reachable on this network")
    }

    override suspend fun history(deviceId: String): List<PastPrint> =
        ElegooJobs.history(request(connected(), ElegooPrinterChannel.M_HISTORY, JsonObject(emptyMap())).obj("result").arr("history_task_list").orEmpty())

    override suspend fun reprint(deviceId: String, job: PastPrint): Reprint {
        val name = job.file ?: throw IOException("The file is no longer on the printer.")
        val l = connected()
        requireReady(state())
        val detail = try {
            request(l, ElegooPrinterChannel.M_FILE_DETAIL, buildJsonObject { put("storage_media", "local"); put("filename", name) }).obj("result")
        } catch (e: ElegooPrinterError) {
            throw IOException("The printer can't open this file (error ${e.code}). It may have been deleted.")
        }
        val canvas = try {
            request(l, ElegooPrinterChannel.M_CANVAS_STATUS, JsonObject(emptyMap())).obj("result").obj("canvas_info")
        } catch (e: ElegooPrinterError) {
            status.obj("canvas_info")
        }
        return ElegooJobs.reprint(name, detail.arr("color_map"), canvas)
    }

    override suspend fun printAgain(deviceId: String, print: Reprint, choice: ReprintChoice) {
        val l = connected()
        requireReady(state())
        ElegooJobs.start(print, choice) { method, params -> request(l, method, params) }
    }

    private fun state() = status.obj("machine_status").let { ElegooStatus.state(it.int("status"), it.int("sub_status")) }

    override suspend fun timelapses(deviceId: String): List<Timelapse> =
        ElegooTimelapses.parse(request(connected(), ElegooPrinterChannel.M_HISTORY, JsonObject(emptyMap()))).filter { !it.failed }.map { it.video }

    override suspend fun downloadTimelapse(deviceId: String, video: Timelapse, target: File, progress: SendProgress) {
        val path = if (video.needsRender) render(video, progress) else video.id
        progress.update(0, "Copying the video…")
        val url = "http://$host/download".toHttpUrl().newBuilder()
            // Where Elegoo's own pages put the access code.
            .addQueryParameter("X-Token", code).addQueryParameter("file_name", path).build()
        try {
            ctx.http.download(Request.Builder().url(url).header("X-Token", code).build(), target, video.sizeBytes) { progress.update(it, null) }
        } catch (e: java.net.SocketTimeoutException) {
            // The printer doesn't answer at all for a file it doesn't have.
            throw IOException("The printer didn't send the video. It may have been deleted.", e)
        }
    }

    /** Has the printer turn its pictures into a video, and returns the video's path. */
    private suspend fun render(video: Timelapse, progress: SendProgress): String {
        val l = connected()
        if (status.obj("machine_status").int("status") != 1) throw IOException("The printer makes the video itself and is busy now. Try again when it's idle.")
        progress.update(null, "The printer is making the video…")
        try {
            request(l, M_RENDER, buildJsonObject { put("url", video.id) })
        } catch (e: ElegooPrinterError) {
            throw IOException("The printer couldn't make the video (error ${e.code})")
        }
        // The reply only says it was asked; the history shows when it is done.
        val end = System.currentTimeMillis() + RENDER_TIMEOUT_MS
        while (System.currentTimeMillis() < end) {
            delay(3_000)
            val history = try {
                request(l, ElegooPrinterChannel.M_HISTORY, JsonObject(emptyMap()))
            } catch (e: IOException) {
                continue // it can be too busy to answer meanwhile
            }
            val now = ElegooTimelapses.parse(history).firstOrNull { it.taskId == video.taskId } ?: continue
            if (now.failed) throw IOException("The printer couldn't make the video")
            if (!now.video.needsRender) return now.video.id
        }
        throw IOException("The printer is taking too long to make the video. Look again later.")
    }

    private val pending = ConcurrentHashMap<Int, CompletableDeferred<JsonElement>>()
    private val nextId = AtomicInteger(2000)

    /** One request on the printer's API topic; replies are matched by id. */
    private suspend fun request(l: MqttLink, method: Int, params: JsonObject): JsonElement {
        val id = nextId.incrementAndGet()
        val waiter = CompletableDeferred<JsonElement>()
        pending[id] = waiter
        try {
            l.send("elegoo/$serial/$clientId/api_request", buildJsonObject { put("id", id); put("method", method); put("params", params) }.toString())
            val reply = withTimeoutOrNull(10_000) { waiter.await() } ?: throw ElegooNoAnswer("The printer did not answer")
            val err = (reply.el("result") as? JsonObject).int("error_code") ?: 0
            if (err != 0) throw ElegooPrinterError(err, method)
            return reply
        } finally {
            pending.remove(id)
        }
    }

    private fun deviceId() = serial.ifEmpty { host }
    private fun offline() = PrinterStatus(account.id, deviceId(), account.label, "Centauri Carbon 2", Brand.ELEGOO, VIA, PrinterState.OFFLINE)

    private suspend fun fetchSerial(): String {
        // The access code goes in a header. Elegoo's own slicer also puts it in the address, so
        // firmware that only reads it there gets a second try with it, instead of it always
        // travelling in a URL.
        suspend fun systemInfo(inAddress: Boolean): JsonElement? {
            val url = "http://$host/system/info" + if (inAddress) "?X-Token=" + java.net.URLEncoder.encode(code, "UTF-8") else ""
            return try {
                ctx.http.fetchJson(Request.Builder().url(url).header("X-Token", code).build(), authErrors = inAddress)
            } catch (e: HttpException) {
                if (!inAddress && (e.code == 401 || e.code == 403)) return null
                throw IOException(e.message, e)
            }
        }
        val reply = systemInfo(false)?.takeIf { (it.int("error_code") ?: 0) == 0 } ?: systemInfo(true)
        val err = reply.int("error_code") ?: 0
        if (err != 0) throw AuthException("The printer rejected the access code (error $err)")
        return reply.obj("system_info").str("sn") ?: throw IOException("The printer did not report a serial number")
    }

    private fun createLink(): MqttLink {
        val base = "elegoo/$serial/"
        return MqttLink(
            uri = "tcp://$host:1883",
            username = "elegoo",
            password = code,
            clientId = clientId,
            topics = listOf(base + clientId + "/api_response", base + "api_status", base + requestId + "/register_response"),
            onConnected = { l -> l.publish(base + "api_register", """{"client_id":"$clientId","request_id":"$requestId"}""") },
        ) { topic, payload -> onMessage(topic, payload) }
    }

    private fun onMessage(topic: String, payload: String) {
        val msg = parseJson(payload) ?: return
        if (topic.endsWith("/register_response")) {
            if (msg.str("error") == "ok")
                link?.publish("elegoo/$serial/$clientId/api_request", """{"id":1,"method":$M_STATUS,"params":{}}""")
            return
        }
        if (topic.endsWith("/api_response")) pending[msg.int("id") ?: 0]?.let { it.complete(msg); return }
        val result = msg.el("result") as? JsonObject ?: return
        val method = msg.int("method")
        when {
            method == M_STATUS_PUSH -> status = status?.let { mergeJson(it, result) } ?: result
            topic.endsWith("/api_response") && (method == M_STATUS || msg.int("id") == 1) -> status = result
            else -> return
        }
        statusAt = System.currentTimeMillis()
    }

    override fun close() {
        link?.close()
        link = null
    }

    private companion object {
        const val VIA = "LAN"
        const val DEFAULT_ACCESS_CODE = "123456"
        const val M_STATUS = 1002
        const val M_RENDER = 1051
        const val RENDER_TIMEOUT_MS = 5 * 60_000L
        const val CHUNK = 1L shl 20
        const val M_STATUS_PUSH = 6000
    }
}
