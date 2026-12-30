package app.unifiedslicer.companion.core.source.lan

import app.unifiedslicer.companion.core.source.FileBrowsable
import app.unifiedslicer.companion.core.source.HistoryCapable
import app.unifiedslicer.companion.core.model.PrinterFile
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.Reprint
import app.unifiedslicer.companion.core.model.ReprintChoice
import app.unifiedslicer.companion.core.source.ReprintCapable
import app.unifiedslicer.companion.core.source.requireReady
import app.unifiedslicer.companion.core.net.long
import app.unifiedslicer.companion.core.source.motionGcode
import app.unifiedslicer.companion.core.source.Controllable
import app.unifiedslicer.companion.core.source.PrinterCommand
import app.unifiedslicer.companion.core.camera.CameraCapable
import app.unifiedslicer.companion.core.camera.CameraFeed
import app.unifiedslicer.companion.core.net.arr
import app.unifiedslicer.companion.core.net.bool
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.Timelapse
import app.unifiedslicer.companion.core.net.HttpException
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.num
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.str
import app.unifiedslicer.companion.core.net.download
import app.unifiedslicer.companion.core.net.fetchText
import app.unifiedslicer.companion.core.net.fileBody
import app.unifiedslicer.companion.core.net.forUploads
import app.unifiedslicer.companion.core.source.PrintCapable
import app.unifiedslicer.companion.core.source.PrintJob
import app.unifiedslicer.companion.core.source.SendProgress
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.source.TimelapseCapable
import okhttp3.MultipartBody
import kotlinx.serialization.json.JsonElement
import java.io.File

/** Klipper through Moonraker's HTTP API. */
class MoonrakerSource(account: LanPrinter, ctx: SourceContext) : HttpPrinterSource(account, ctx), PrintCapable, Controllable, CameraCapable, FileBrowsable, HistoryCapable, ReprintCapable, TimelapseCapable {
    override val via = "LAN · Moonraker"

    override suspend fun read(): PrinterStatus {
        val reply = try {
            get("/printer/objects/query?print_stats&virtual_sdcard&display_status&extruder&heater_bed")
        } catch (e: HttpException) {
            // Moonraker is up but Klipper is not ready (shutdown, firmware restart, MCU error).
            if (e.code == 503 || e.code == 400) return status(PrinterState.FAILED).copy(alert = "Klipper not ready")
            throw e
        }
        return parse(reply.obj("result").obj("status"))
    }

    override suspend fun print(deviceId: String, job: PrintJob, progress: SendProgress) {
        progress.update(0, "Uploading to the printer…")
        val size = job.file.length().coerceAtLeast(1)
        val body = MultipartBody.Builder().setType(MultipartBody.FORM)
            .addFormDataPart("root", "gcodes")
            .addFormDataPart("print", "true")
            .addFormDataPart("file", job.name, fileBody(job.file) { progress.update((it * 100 / size).toInt(), null) })
            .build()
        ctx.http.forUploads().fetchText(request("/server/files/upload").post(body).build())
        progress.update(100, "Print started")
    }

    override suspend fun control(deviceId: String, command: PrinterCommand) = when (command) {
        PrinterCommand.Pause -> post("/printer/print/pause")
        PrinterCommand.Resume -> post("/printer/print/resume")
        PrinterCommand.Stop -> post("/printer/print/cancel")
        is PrinterCommand.SetNozzle -> gcode("M104 S${command.celsius}")
        is PrinterCommand.SetBed -> gcode("M140 S${command.celsius}")
        PrinterCommand.Home, is PrinterCommand.Move, is PrinterCommand.Extrude, PrinterCommand.MotorsOff -> gcode(motionGcode(command)!!)
        is PrinterCommand.Light, is PrinterCommand.Speed -> throw java.io.IOException("Not available on Klipper printers from this app")
    }

    private suspend fun gcode(script: String) =
        post("/printer/gcode/script?script=" + java.net.URLEncoder.encode(script, "UTF-8").replace("+", "%20"))

    /** The first webcam configured in Moonraker, else the usual mjpg-streamer address. */
    override suspend fun camera(deviceId: String): CameraFeed {
        val cam = runCatching { get("/server/webcams/list").obj("result").arr("webcams")?.firstOrNull { it.bool("enabled") != false } }.getOrNull()
        val url = cam.str("snapshot_url")?.takeIf { it.isNotBlank() } ?: "/webcam/?action=snapshot"
        return CameraFeed.Http(resolve(url))
    }

    override suspend fun files(deviceId: String): List<PrinterFile> =
        get("/server/files/list?root=gcodes").arr("result").orEmpty().mapNotNull { f ->
            val path = f.str("path") ?: return@mapNotNull null
            PrinterFile(path, sizeBytes = f.long("size"), modifiedAt = f.num("modified")?.let { (it * 1000).toLong() })
        }.sortedByDescending { it.modifiedAt ?: 0 }

    override suspend fun printFile(deviceId: String, file: PrinterFile) =
        post("/printer/print/start?filename=" + encodePath(file.path))

    /** The videos of the moonraker-timelapse add-on, which registers its folder as "timelapse". */
    override suspend fun timelapses(deviceId: String): List<Timelapse> {
        val list = try {
            get("/server/files/list?root=timelapse")
        } catch (e: HttpException) {
            if (e.code == 400 || e.code == 404) return emptyList() // the add-on isn't installed
            throw e
        }
        return list.arr("result").orEmpty().mapNotNull { f ->
            val path = f.str("path")?.takeIf { it.endsWith(".mp4", ignoreCase = true) } ?: return@mapNotNull null
            val name = path.substringAfterLast('/')
            Timelapse(path, name, title = name.substringBeforeLast('.'), sizeBytes = f.long("size"), recordedAt = f.num("modified")?.let { (it * 1000).toLong() })
        }.sortedByDescending { it.recordedAt ?: 0 }
    }

    override suspend fun downloadTimelapse(deviceId: String, video: Timelapse, target: File, progress: SendProgress) {
        progress.update(0, "Copying the video…")
        ctx.http.download(request("/server/files/timelapse/" + encodePath(video.id)).build(), target, video.sizeBytes) { progress.update(it, null) }
    }

    override suspend fun history(deviceId: String): List<PastPrint> =
        parseHistory(get("/server/history/list?limit=30&order=desc"))

    override suspend fun reprint(deviceId: String, job: PastPrint): Reprint {
        requireReady(refresh().single().state)
        return Reprint(job.file ?: throw java.io.IOException("The file is no longer on the printer."))
    }

    override suspend fun printAgain(deviceId: String, print: Reprint, choice: ReprintChoice) {
        requireReady(refresh().single().state)
        printFile(deviceId, PrinterFile(print.file))
    }

    fun parseHistory(reply: JsonElement): List<PastPrint> = reply.obj("result").arr("jobs").orEmpty().mapNotNull { j ->
        val name = j.str("filename") ?: return@mapNotNull null
        val status = j.str("status")
        PastPrint(
            name = name.substringAfterLast('/'),
            state = when (status) {
                "completed" -> PrinterState.FINISHED
                "in_progress" -> PrinterState.PRINTING
                "cancelled", "error", "klippy_shutdown", "klippy_disconnect", "server_exit", "interrupted" -> PrinterState.FAILED
                else -> PrinterState.UNKNOWN
            },
            startedAt = j.num("start_time")?.let { (it * 1000).toLong() },
            durationSeconds = j.num("print_duration")?.toLong()?.takeIf { it > 0 },
            note = when (status) { "cancelled" -> "Cancelled"; "klippy_shutdown", "klippy_disconnect" -> "Klipper stopped"; else -> null },
            // Moonraker says when the file was deleted since.
            file = name.takeIf { status != "in_progress" && j.bool("exists") != false },
        )
    }

    fun parse(s: JsonElement?): PrinterStatus {
        val ps = s.obj("print_stats")
        val state = when (ps.str("state")) {
            "standby" -> PrinterState.IDLE
            "printing" -> PrinterState.PRINTING
            "paused" -> PrinterState.PAUSED
            "complete" -> PrinterState.FINISHED
            "cancelled", "error" -> PrinterState.FAILED
            else -> PrinterState.UNKNOWN
        }
        val printing = state.active || state == PrinterState.FINISHED
        val progress = s.obj("virtual_sdcard").num("progress") ?: s.obj("display_status").num("progress")
        val duration = ps.num("print_duration")
        val remaining = if (progress != null && duration != null && progress > 0.01)
            (duration / progress - duration).toLong() else null
        return status(state).copy(
            progress = progress?.let { (it * 100).toInt() }?.takeIf { printing },
            remainingSeconds = remaining?.takeIf { state.active && it > 0 },
            layer = ps.obj("info").int("current_layer")?.takeIf { printing },
            totalLayers = ps.obj("info").int("total_layer")?.takeIf { printing && it > 0 },
            file = ps.str("filename")?.takeIf { printing },
            nozzle = s.temp("extruder"),
            bed = s.temp("heater_bed"),
            alert = ps.str("message")?.takeIf { state == PrinterState.FAILED },
        )
    }
}
