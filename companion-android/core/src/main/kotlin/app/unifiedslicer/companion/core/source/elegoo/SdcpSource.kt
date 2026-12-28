package app.unifiedslicer.companion.core.source.elegoo

import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.Temperature
import app.unifiedslicer.companion.core.net.arr
import app.unifiedslicer.companion.core.net.asNumber
import app.unifiedslicer.companion.core.net.bareHost
import app.unifiedslicer.companion.core.net.fetchText
import app.unifiedslicer.companion.core.net.fileBody
import app.unifiedslicer.companion.core.net.forUploads
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.long
import app.unifiedslicer.companion.core.net.md5
import app.unifiedslicer.companion.core.net.mergeJson
import app.unifiedslicer.companion.core.net.num
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.net.str
import app.unifiedslicer.companion.core.net.toHex
import app.unifiedslicer.companion.core.source.Controllable
import app.unifiedslicer.companion.core.source.PrintCapable
import app.unifiedslicer.companion.core.source.PrintJob
import app.unifiedslicer.companion.core.source.PrinterCommand
import app.unifiedslicer.companion.core.source.PrinterSource
import app.unifiedslicer.companion.core.source.SendProgress
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.source.awaitCondition
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.withTimeoutOrNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import kotlinx.serialization.json.putJsonObject
import okhttp3.MultipartBody
import okhttp3.Request
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import java.io.IOException
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap

/**
 * Elegoo printers that speak SDCP 3.0 on the local network: the Centauri Carbon and the Saturn 4,
 * Mars 5 and Jupiter resin printers. As in the desktop app (ElegooLink, SdcpStatus): a websocket
 * on port 3030 for status and commands, and uploads to http://<ip>:3030/uploadFile/upload.
 * No access code. Older resin printers (Saturn 3 Ultra, Mars 4 Ultra) speak SDCP V1, which needs
 * the phone to run a broker the printer connects to, and are not covered.
 */
class SdcpSource(override val account: LanPrinter, private val ctx: SourceContext) : PrinterSource, PrintCapable, Controllable {
    private val host = bareHost(account.host)
    @Volatile private var socket: WebSocket? = null
    @Volatile private var open = false
    @Volatile private var status: JsonObject? = null
    @Volatile private var statusAt = 0L
    @Volatile private var attributes: JsonObject? = null
    private val pending = ConcurrentHashMap<Int, CompletableDeferred<JsonObject>>()

    override suspend fun refresh(): List<PrinterStatus> {
        // A printer that went quiet (switched off, left the network) gets a fresh connection.
        if (open && statusAt > 0 && System.currentTimeMillis() - statusAt > 60_000) {
            socket?.cancel()
            open = false
        }
        if (!open) {
            status = null // from before the connection was lost
            connect()
            awaitCondition(8_000) { open && status != null }
            if (!open) return listOf(offline())
        }
        // Asking again keeps the connection in use and the status current.
        send(CMD_STATUS)
        val s = status ?: return listOf(offline().copy(state = PrinterState.UNKNOWN))
        return listOf(SdcpStatus.toStatus(account.id, host, account.label, model(), s, statusAt))
    }

    override suspend fun print(deviceId: String, job: PrintJob, progress: SendProgress) {
        progress.update(0, "Connecting to the printer…")
        refresh()
        if (!open) throw IOException("The printer is not reachable on this network")
        val now = status?.let { SdcpStatus.state(it) }
        if (now != null && (now.active || now == PrinterState.PREPARING)) throw IOException("The printer is busy")

        progress.update(0, "Uploading to the printer…")
        val size = job.file.length()
        val digest = md5(job.file).toHex()
        val uuid = UUID.randomUUID().toString()
        val http = ctx.http.forUploads()
        var offset = 0L
        while (offset < size) {
            val len = minOf(CHUNK, size - offset)
            val body = MultipartBody.Builder().setType(MultipartBody.FORM)
                .addFormDataPart("Check", "1")
                .addFormDataPart("S-File-MD5", digest)
                .addFormDataPart("Offset", offset.toString())
                .addFormDataPart("Uuid", uuid)
                .addFormDataPart("TotalSize", size.toString())
                .addFormDataPart("File", job.name, fileBody(job.file, offset = offset, length = len))
                .build()
            val reply = parseJson(http.fetchText(Request.Builder().url("http://$host:$PORT/uploadFile/upload").post(body).build()))
            val code = reply.str("code")
            if (code != "000000") throw IOException("The printer refused the upload (error ${code ?: "unknown"})")
            offset += len
            progress.update((offset * 100 / size.coerceAtLeast(1)).toInt(), null)
        }

        progress.update(100, "Starting the print…")
        val fdm = status?.let { SdcpStatus.isFdm(it) } == true
        val ack = request(CMD_START) {
            put("Filename", "/local/" + job.name)
            put("StartLayer", 0)
            // The Centauri Carbon also wants its start options; the desktop app's defaults.
            if (fdm) { put("Calibration_switch", 0); put("PrintPlatformType", 0); put("Tlp_Switch", 0) }
        }.int("Ack")
        when (ack) {
            0 -> progress.update(100, "Print started")
            1 -> throw IOException("The printer is busy. The file is on the printer; start it from its screen.")
            2 -> throw IOException("The printer couldn't find the file. Try again.")
            3 -> throw IOException("The file was damaged on the way. Try again.")
            4 -> throw IOException("The printer couldn't read the file.")
            5 -> throw IOException("The file was sliced for a different screen resolution.")
            else -> throw IOException("The printer refused to start the print (error $ack)")
        }
    }

    override suspend fun control(deviceId: String, command: PrinterCommand) {
        val cmd = when (command) {
            PrinterCommand.Pause -> CMD_PAUSE
            PrinterCommand.Stop -> CMD_STOP
            PrinterCommand.Resume -> CMD_RESUME
            else -> throw IOException("Not available on this printer from this app")
        }
        refresh()
        val ack = request(cmd) {}.int("Ack")
        if (ack != 0) throw IOException("The printer refused (error $ack)")
    }

    private fun model() = attributes?.let { it.str("MachineName") ?: it.str("Name") }.orEmpty()
    private fun offline() = PrinterStatus(account.id, host, account.label, model(), Brand.ELEGOO, VIA, PrinterState.OFFLINE)

    private fun connect() {
        socket?.cancel()
        open = false
        socket = ctx.http.newWebSocket(Request.Builder().url("ws://$host:$PORT/websocket").build(), object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) {
                if (webSocket !== socket) return
                open = true
                send(CMD_ATTRIBUTES)
                send(CMD_STATUS)
            }

            override fun onMessage(webSocket: WebSocket, text: String) {
                if (webSocket === socket) handle(text)
            }

            override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) = closed(webSocket)
            override fun onClosed(webSocket: WebSocket, code: Int, reason: String) = closed(webSocket)
        })
    }

    private fun closed(webSocket: WebSocket) {
        if (webSocket !== socket) return
        open = false
        socket = null
        pending.values.forEach { it.completeExceptionally(IOException("The printer closed the connection")) }
        pending.clear()
    }

    private fun handle(text: String) {
        val msg = parseJson(text) as? JsonObject ?: return
        (msg["Status"] as? JsonObject)?.let { s ->
            status = status?.let { mergeJson(it, s) } ?: s
            statusAt = System.currentTimeMillis()
        }
        (msg["Attributes"] as? JsonObject)?.let { attributes = it }
        val data = msg.obj("Data") ?: return
        val cmd = data.int("Cmd") ?: return
        val reply = data.obj("Data") ?: JsonObject(emptyMap())
        if (cmd == CMD_ATTRIBUTES) reply.obj("Attributes")?.let { attributes = it }
        pending.remove(cmd)?.complete(reply)
    }

    private fun send(cmd: Int, data: JsonObject = JsonObject(emptyMap())) {
        socket?.send(buildJsonObject {
            put("Id", "")
            putJsonObject("Data") {
                put("Cmd", cmd)
                put("Data", data)
                put("RequestID", UUID.randomUUID().toString().replace("-", ""))
                put("MainboardID", attributes?.str("MainboardID").orEmpty())
                put("TimeStamp", System.currentTimeMillis() / 1000)
                put("From", 1)
            }
        }.toString())
    }

    /** Sends [cmd] and waits for the printer's reply to it. */
    private suspend fun request(cmd: Int, data: kotlinx.serialization.json.JsonObjectBuilder.() -> Unit): JsonObject {
        val waiter = CompletableDeferred<JsonObject>()
        pending[cmd] = waiter
        send(cmd, buildJsonObject(data))
        return withTimeoutOrNull(15_000) { waiter.await() }
            ?: run { pending.remove(cmd); throw IOException("The printer did not answer") }
    }

    override fun close() {
        socket?.close(1000, null)
        socket = null
        open = false
    }

    companion object {
        const val VIA = "LAN"
        private const val PORT = 3030
        private const val CHUNK = 1L shl 20
        private const val CMD_STATUS = 0
        private const val CMD_ATTRIBUTES = 1
        private const val CMD_START = 128
        private const val CMD_PAUSE = 129
        private const val CMD_STOP = 130
        private const val CMD_RESUME = 131
    }
}

/** Reads an SDCP 3.0 Status object, the same way as the desktop app's SdcpStatus.cpp. */
object SdcpStatus {
    // The machine's CurrentStatus list and the print job's PrintInfo.Status.
    private const val MACHINE_PRINTING = 1
    private const val PRINT_PAUSING = 5
    private const val PRINT_PAUSED = 6
    private const val PRINT_STOPPED = 8
    private const val PRINT_COMPLETE = 9

    /** The Centauri Carbon reports a nozzle; the resin printers don't. */
    fun isFdm(s: JsonObject) = s.num("TempOfNozzle") != null

    fun state(s: JsonObject): PrinterState {
        val machine = s.arr("CurrentStatus")?.mapNotNull { it.asNumber()?.toInt() }.orEmpty()
        val printStatus = s.obj("PrintInfo").int("Status") ?: 0
        val printing = MACHINE_PRINTING in machine && printStatus != PRINT_STOPPED && printStatus != PRINT_COMPLETE
        return when {
            printing && (printStatus == PRINT_PAUSING || printStatus == PRINT_PAUSED) -> PrinterState.PAUSED
            printing -> PrinterState.PRINTING
            // Sending or checking a file, or running a test.
            machine.any { it > MACHINE_PRINTING } -> PrinterState.PREPARING
            printStatus == PRINT_COMPLETE -> PrinterState.FINISHED
            printStatus == PRINT_STOPPED -> PrinterState.FAILED
            else -> PrinterState.IDLE
        }
    }

    fun toStatus(accountId: String, deviceId: String, name: String, model: String, s: JsonObject, updatedAt: Long): PrinterStatus {
        val state = state(s)
        val info = s.obj("PrintInfo")
        val layer = info.int("CurrentLayer")
        val total = info.int("TotalLayer")?.takeIf { it > 0 }
        val shown = state.active || state == PrinterState.FINISHED
        val progress = info.int("Progress")?.takeIf { it in 0..100 }
            ?: if (layer != null && total != null) (layer * 100 / total).coerceIn(0, 100) else null
        val fdm = isFdm(s)
        // Print time counts in seconds on the Centauri Carbon and in milliseconds on resin printers.
        val left = run {
            val current = info.long("CurrentTicks") ?: return@run null
            val all = info.long("TotalTicks")?.takeIf { it > 0 } ?: return@run null
            ((all - current).coerceAtLeast(0) / if (fdm) 1 else 1000).takeIf { it > 0 }
        }
        fun temp(current: String, target: String) =
            s.num(current)?.let { Temperature(it, s.num(target)?.takeIf { t -> t > 0 }) }
        return PrinterStatus(
            accountId = accountId,
            deviceId = deviceId,
            name = name,
            model = model,
            brand = Brand.ELEGOO,
            via = SdcpSource.VIA,
            state = state,
            progress = progress?.takeIf { shown },
            remainingSeconds = left?.takeIf { state.active },
            layer = layer?.takeIf { shown && total != null },
            totalLayers = total?.takeIf { shown },
            file = info.str("Filename")?.takeIf { shown && it.isNotEmpty() },
            nozzle = if (fdm) temp("TempOfNozzle", "TempTargetNozzle") else null,
            bed = temp("TempOfHotbed", "TempTargetHotbed"),
            chamber = temp("TempOfBox", "TempTargetBox"),
            updatedAt = updatedAt,
        )
    }
}
