package app.unifiedslicer.companion.core.source.elegoo

import app.unifiedslicer.companion.core.source.Controllable
import app.unifiedslicer.companion.core.source.HistoryCapable
import app.unifiedslicer.companion.core.source.ReprintCapable
import app.unifiedslicer.companion.core.source.requireReady
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.Reprint
import app.unifiedslicer.companion.core.model.ReprintChoice
import app.unifiedslicer.companion.core.source.PrinterCommand
import app.unifiedslicer.companion.core.model.ElegooAccount
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.core.net.AuthException
import app.unifiedslicer.companion.core.net.HttpException
import app.unifiedslicer.companion.core.net.LenientJson
import app.unifiedslicer.companion.core.net.arr
import app.unifiedslicer.companion.core.net.bool
import app.unifiedslicer.companion.core.net.el
import app.unifiedslicer.companion.core.net.fetchJson
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.jsonBody
import app.unifiedslicer.companion.core.net.long
import app.unifiedslicer.companion.core.net.str
import app.unifiedslicer.companion.core.net.fetchText
import app.unifiedslicer.companion.core.net.fileBody
import app.unifiedslicer.companion.core.net.forUploads
import app.unifiedslicer.companion.core.net.md5
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.toHex
import app.unifiedslicer.companion.core.source.PrintCapable
import app.unifiedslicer.companion.core.source.PrintJob
import app.unifiedslicer.companion.core.source.PrinterSource
import app.unifiedslicer.companion.core.source.SendProgress
import app.unifiedslicer.companion.core.source.hasExtension
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.delay
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import app.unifiedslicer.companion.core.source.SourceContext
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.Request
import java.io.IOException
import java.util.concurrent.ConcurrentHashMap

/**
 * Elegoo Cloud (matrix.elegoo.com), as used by ElegooSlicer and Unified Slicer: bound printers
 * from device/list, last reported status from device/report-data/list.
 */
class ElegooCloudSource(account: ElegooAccount, private val ctx: SourceContext) : PrinterSource, PrintCapable, Controllable, HistoryCapable, ReprintCapable {
    @Volatile override var account: ElegooAccount = account
        private set
    private val renewal = Mutex()

    override suspend fun refresh(): List<PrinterStatus> {
        val list = call("GET", "/api/v1/device-management-server/device/list")
        val devices = (list.el("data") as? kotlinx.serialization.json.JsonArray).orEmpty()
        val failures = ConcurrentHashMap<String, IOException>()
        val statuses = coroutineScope {
            devices.mapNotNull { d ->
                val serial = d.str("serialNo") ?: return@mapNotNull null
                val model = d.str("pcode").orEmpty()
                val name = d.str("deviceName") ?: model.ifEmpty { serial }
                val online = d.bool("online") ?: d.int("onlineStatus")?.let { it == 1 }
                async {
                    if (online == false) return@async PrinterStatus(account.id, serial, name, model, Brand.ELEGOO, VIA, PrinterState.OFFLINE)
                    val (report, updated) = try {
                        report(serial)
                    } catch (e: AuthException) {
                        throw e
                    } catch (e: IOException) {
                        failures[serial] = e
                        return@async PrinterStatus(account.id, serial, name, model, Brand.ELEGOO, VIA, PrinterState.UNKNOWN)
                    }
                    ElegooStatus.toStatus(account.id, serial, name, model, VIA, report, updated.takeIf { it > 0 } ?: System.currentTimeMillis())
                }
            }.awaitAll()
        }
        // No report at all because the network or the service is down: throw, so the last known printers stay.
        if (statuses.count { it.state != PrinterState.OFFLINE } == failures.size) failures.values.firstOrNull(::isOutage)?.let { throw it }
        return statuses
    }

    /** Whether [e] is the connection or the whole service failing, rather than an answer about one printer. */
    private fun isOutage(e: IOException) = when (e) {
        is HttpException -> e.code >= 500 || e.code == 429
        else -> e.message?.startsWith("Elegoo API") != true
    }

    /** The cloud's last report as {group: {field: value}}, plus its newest update time. */
    private suspend fun report(serial: String): Pair<JsonObject, Long> {
        val reply = call("GET", "/api/v1/device-management-server/device/report-data/list?deviceCode=" +
                java.net.URLEncoder.encode(serial, "UTF-8"))
        return parseReport(reply.el("data"))
    }

    /**
     * Cloud print as ElegooSlicer does it: upload to Elegoo's storage, tell the printer over
     * messaging to download it (1057, progress 6006), then start it (1020).
     */
    override suspend fun print(deviceId: String, job: PrintJob, progress: SendProgress) {
        if (ctx.rtm == null) throw IOException("Elegoo cloud printing is not available on this device")
        val serial = deviceId
        val name = if (hasExtension(job.name, ".gcode", ".3mf")) job.name else job.name + ".gcode"
        progress.update(0, "Checking the printer…")
        if (report(serial).first.obj("machine_status").int("status") == 2)
            throw IOException("The printer is busy with another print")

        val md5 = md5(job.file)
        val hex = md5.toHex()
        val ext = "." + name.substringAfterLast('.').lowercase()
        val serverName = account.userId.takeLast(6) + "_" + serial.takeLast(6) + "_" + hex + ext
        val before = fileCreateTime(serial, name)

        progress.update(0, "Uploading to the Elegoo cloud…")
        val md5Base64 = java.util.Base64.getEncoder().encodeToString(md5)
        val slot = call("GET", "/api/v1/device-management-server/oss/biz-entrypoint?filename=" + enc(serverName) +
                "&bucketAlias=iot-private&module=gcode&fileMd5=" + enc(md5Base64)).obj("data")
        val entry = slot.str("entrypoint") ?: throw IOException("Elegoo did not provide an upload slot")
        val url = slot.str("accessUrl") ?: throw IOException("Elegoo did not provide an upload slot")
        val size = job.file.length().coerceAtLeast(1)
        // Cloudflare in front of the bucket rejects requests without a client identity (fetchText adds ours).
        ctx.http.forUploads().fetchText(
            Request.Builder().url(entry).header("Content-MD5", md5Base64)
                .put(fileBody(job.file) { progress.update((it * 50 / size).toInt(), null) }).build()
        )

        progress.update(50, "Connecting to the printer…")
        val channel = openChannel(serial)
        try {
            val task = buildJsonObject { put("taskID", serial) }
            runCatching { channel.request(ElegooPrinterChannel.M_CANCEL_DOWNLOAD, task, 5) } // nothing to cancel is fine
            delay(1000)
            channel.download = null
            progress.update(50, "The printer is downloading the file…")
            channel.request(ElegooPrinterChannel.M_DOWNLOAD_FILE, buildJsonObject {
                put("filename", name); put("url", url); put("md5", hex); put("taskID", serial)
            }, 15)
            try {
                awaitDownload(channel, serial, name, before, progress)
            } catch (e: CancellationException) {
                withContext(NonCancellable) { runCatching { channel.request(ElegooPrinterChannel.M_CANCEL_DOWNLOAD, task, 5, needReply = false) } }
                throw e
            }

            progress.update(100, "Starting the print…")
            ElegooJobs.start(name) { method, params -> channel.request(method, params, 10) }
            progress.update(100, "Print started")
        } finally {
            channel.close()
        }
    }

    /** A messaging session with one printer; the caller closes it. */
    private suspend fun openChannel(serial: String): ElegooPrinterChannel {
        val rtm = ctx.rtm ?: throw IOException("Elegoo cloud control is not available on this device")
        val token = call("GET", "/api/v1/device-management-server/device/list/agora-token?source=slicer").obj("data").obj("agoraToken")
        val rtmUser = token.str("rtmUserId") ?: throw IOException("Elegoo did not return a messaging token for this account")
        val rtmToken = token.str("rtmToken") ?: throw IOException("Elegoo did not return a messaging token for this account")
        return ElegooPrinterChannel.open(rtm, token.str("userId").orEmpty(), rtmUser, rtmToken, serial)
    }

    override suspend fun control(deviceId: String, command: PrinterCommand) {
        val (method, params) = elegooRequest(command)
        val channel = openChannel(deviceId)
        try {
            channel.request(method, params, 10)
        } finally {
            channel.close()
        }
    }

    /** The print history Elegoo's cloud keeps, as the desktop app's printer page reads it. */
    override suspend fun history(deviceId: String): List<PastPrint> {
        val page = call("GET", "/api/v1/device-management-server/device/event-data/page?deviceCode=" + enc(deviceId) +
                "&pageNo=1&pageSize=30&eventKey=history_task&sort=create_time,desc").obj("data")
        return ElegooJobs.history(page.arr("list").orEmpty().mapNotNull { ElegooJobs.unpack(it.el("eventValue")) })
    }

    override suspend fun reprint(deviceId: String, job: PastPrint): Reprint {
        if (ctx.rtm == null) throw IOException("Elegoo cloud printing is not available on this device")
        val name = job.file ?: throw IOException("The file is no longer on the printer.")
        val report = report(deviceId).first
        requireReady(state(report))
        val detail = call("GET", "/api/v1/device-management-server/local-file/filename?serialNo=" + enc(deviceId) + "&filename=" + enc(name)).obj("data")
        if (detail.str("filename") == null) throw IOException("The file is no longer on the printer. Send it again from your computer.")
        // Ask the printer itself which spools are loaded: the cloud's copy can be old.
        val channel = openChannel(deviceId)
        val canvas = try {
            channel.request(ElegooPrinterChannel.M_CANVAS_STATUS).obj("result").obj("canvas_info")
        } catch (e: ElegooPrinterError) {
            report.obj("canvas_info")
        } finally {
            channel.close()
        }
        return ElegooJobs.reprint(name, ElegooJobs.unpack(detail.el("colorMap")), canvas)
    }

    override suspend fun printAgain(deviceId: String, print: Reprint, choice: ReprintChoice) {
        requireReady(state(report(deviceId).first))
        val channel = openChannel(deviceId)
        try {
            ElegooJobs.start(print, choice) { method, params -> channel.request(method, params, 10) }
        } finally {
            channel.close()
        }
    }

    private fun state(report: JsonObject) = report.obj("machine_status").let { ElegooStatus.state(it.int("status"), it.int("sub_status")) }

    private suspend fun awaitDownload(channel: ElegooPrinterChannel, serial: String, name: String, before: String?, progress: SendProgress) {
        var lastPct = -1
        var lastChange = System.currentTimeMillis()
        while (true) {
            delay(500)
            channel.download?.let { d ->
                val pct = d.int("progress") ?: 0
                if (pct != lastPct) {
                    lastPct = pct
                    lastChange = System.currentTimeMillis()
                    progress.update(50 + pct / 2, null)
                }
                when (d.int("status")) {
                    1 -> return
                    2 -> throw IOException("The printer cancelled the download")
                    3 -> throw IOException("The printer failed to download the file")
                }
            }
            if (System.currentTimeMillis() - lastChange > 60_000) {
                // No progress for a minute: the file may have landed anyway.
                val now = fileCreateTime(serial, name)
                if (now != null && now != before) return
                throw IOException("The printer reported no download progress for 60 seconds")
            }
        }
    }

    /** createTime of a file on the printer as the cloud knows it, or null. */
    private suspend fun fileCreateTime(serial: String, name: String): String? = runCatching {
        call("GET", "/api/v1/device-management-server/local-file/filename?serialNo=" + enc(serial) + "&filename=" + enc(name))
            .obj("data")?.get("createTime")?.toString()
    }.getOrNull()

    private fun enc(s: String) = java.net.URLEncoder.encode(s, "UTF-8").replace("+", "%20")

    private suspend fun call(method: String, path: String, body: JsonElement? = null): JsonElement {
        ensureFreshToken()
        val used = account.accessToken
        return try {
            request(method, path, body, used)
        } catch (e: AuthException) {
            renew(used)
            request(method, path, body, account.accessToken)
        }
    }

    private suspend fun request(method: String, path: String, body: JsonElement?, token: String?): JsonElement {
        val b = Request.Builder().url(apiBase(account.region) + path).header("Accept", "application/json")
        if (token != null) b.header("Authorization", "Bearer $token")
        b.method(method, body?.let { jsonBody(it) })
        val reply = ctx.http.fetchJson(b.build())
        // The API answers HTTP 200 with its own code.
        when (val code = reply.int("code") ?: -1) {
            0 -> return reply
            401, 403 -> throw AuthException("Elegoo sign-in expired")
            else -> throw ApiException(code, "Elegoo API: code $code ${reply.str("msg") ?: reply.str("message").orEmpty()}".trim())
        }
    }

    /** An answer of the API with its own [code]. */
    private class ApiException(val code: Int, message: String) : IOException(message) {
        val isFault get() = code < 0 || code >= 500 || code == 408 || code == 425 || code == 429
    }

    private suspend fun ensureFreshToken() {
        val account = account
        var exp = account.accessExpireMs
        if (exp in 1..9_999_999_999L) exp *= 1000 // seconds, not ms
        if (exp > 1_000_000_000_000L && exp - 60_000 < System.currentTimeMillis() && account.refreshToken.isNotEmpty()) renew(account.accessToken)
    }

    /** Renews the sign-in, unless another caller already replaced the [rejected] token meanwhile. */
    private suspend fun renew(rejected: String) = renewal.withLock {
        // Elegoo replaces the refresh token too: once asked, the new one must be saved.
        if (account.accessToken == rejected) withContext(NonCancellable) { renew() }
    }

    private suspend fun renew() {
        if (account.refreshToken.isEmpty()) throw AuthException("Elegoo sign-in expired")
        val body = buildJsonObject { put("refreshToken", account.refreshToken); put("clientId", "Slicer") }
        val d = try {
            request("POST", "/api/v1/account-center-server/account-auth/token/refresh", body, account.accessToken).el("data")
        } catch (e: HttpException) {
            if (isOutage(e)) throw e // says nothing about the sign-in
            throw AuthException("Elegoo sign-in expired")
        } catch (e: IOException) {
            // A refused refresh token is code 400; a server fault says nothing about the sign-in.
            if (e is AuthException || e is ApiException && !e.isFault) throw AuthException("Elegoo sign-in expired")
            throw e
        }
        val token = d.str("accessToken") ?: throw AuthException("Elegoo sign-in expired")
        account = account.copy(
            accessToken = token,
            refreshToken = d.str("refreshToken") ?: account.refreshToken,
            accessExpireMs = d.long("expiresTime") ?: 0,
        )
        ctx.onAccountUpdated(account)
    }

    companion object {
        private const val VIA = "Elegoo Cloud"
        const val LOGIN_URL = "https://www.nexprint.com/account/slicer-login"

        /** Elegoo's sign-in page only issues device-API tokens to a client that presents itself as ElegooSlicer. */
        const val LOGIN_USER_AGENT = "ElegooSlicer/1.5.3.5 (dark) Mozilla/5.0 (Windows NT 10.0; Win64; x64)"

        fun apiBase(region: String) = if (region == "CN") "https://matrix.elegoo.com.cn" else "https://matrix.elegoo.com"

        fun loginUrl(deviceId: String, dark: Boolean): String =
            LOGIN_URL.toHttpUrl().newBuilder()
                .addQueryParameter("language", "en")
                .addQueryParameter("region", "US")
                .addQueryParameter("theme", if (dark) "dark" else "light")
                .addQueryParameter("deviceId", deviceId)
                .build().toString()

        /** Only Elegoo's own pages may hand the app an account. */
        fun isElegooPage(url: String?): Boolean {
            val u = runCatching { url!!.toHttpUrl() }.getOrNull() ?: return false
            if (u.scheme != "https") return false
            val host = u.host.lowercase()
            return listOf("nexprint.com", "nexprint.cn", "elegoo.com", "elegoo.com.cn").any { host == it || host.endsWith(".$it") }
        }

        /** Builds an account from the sign-in page's report.userInfo params, or null if it carries none. */
        fun accountFromLogin(params: JsonElement?, id: String): ElegooAccount? {
            fun pick(vararg keys: String) = keys.firstNotNullOfOrNull { params.str(it) }
            val token = pick("accessToken", "token") ?: return null
            val user = pick("userId", "accountId") ?: return null
            return ElegooAccount(
                id = id,
                label = pick("nickname", "email") ?: "Elegoo account",
                accessToken = token,
                refreshToken = pick("refreshToken").orEmpty(),
                accessExpireMs = params.long("accessTokenExpireTime") ?: 0,
                userId = user,
            )
        }

        /** report-data/list's data: {group: [{reportLinkKey, reportValue, updateTime}]}. */
        fun parseReport(data: JsonElement?): Pair<JsonObject, Long> {
            var newest = 0L
            val groups = (data as? JsonObject).orEmpty().mapNotNull { (group, items) ->
                val list = items as? kotlinx.serialization.json.JsonArray ?: return@mapNotNull null
                val fields = list.mapNotNull { item ->
                    val key = item.str("reportLinkKey") ?: return@mapNotNull null
                    newest = maxOf(newest, item.long("updateTime") ?: 0L)
                    val raw = item.el("reportValue")
                    // Values come as JSON-encoded strings ("2", "\"name.gcode\"", "{...}").
                    val value = (raw as? JsonPrimitive)?.takeIf { it.isString }?.let {
                        runCatching { LenientJson.parseToJsonElement(it.content) }.getOrNull() ?: it
                    } ?: raw ?: JsonPrimitive(null as String?)
                    key to value
                }.toMap()
                group to JsonObject(fields)
            }.toMap()
            return JsonObject(groups) to newest
        }
    }
}
