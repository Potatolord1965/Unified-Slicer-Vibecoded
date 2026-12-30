package app.unifiedslicer.companion.core.source.elegoo

import app.unifiedslicer.companion.core.model.Timelapse
import app.unifiedslicer.companion.core.net.arr
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.long
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.str
import kotlinx.serialization.json.JsonElement

/** One timelapse in the Centauri Carbon 2's print history. */
class ElegooTimelapse(val taskId: String, val video: Timelapse, val failed: Boolean)

object ElegooTimelapses {
    private const val PICTURES_ONLY = 1
    private const val READY = 2
    private const val FAILED = 3

    /**
     * history_task_list[] of method 1036, newest first; prints without a timelapse are left out.
     * time_lapse_video_url is "picture/<name>" until the video is made, then "video/<name>.mp4".
     * begin_time only orders them: the printer's clock isn't set reliably, so no date is shown.
     */
    fun parse(reply: JsonElement?): List<ElegooTimelapse> =
        reply.obj("result").arr("history_task_list").orEmpty().sortedByDescending { it.long("begin_time") ?: 0 }.mapNotNull { t ->
            val status = t.int("time_lapse_video_status")
            val url = t.str("time_lapse_video_url").orEmpty()
            if (status != PICTURES_ONLY && status != READY && status != FAILED || url.isEmpty() && status != FAILED) return@mapNotNull null
            val task = t.str("task_id") ?: return@mapNotNull null
            val title = t.str("task_name")?.removeSuffix(".gcode") ?: "Timelapse"
            val video = Timelapse(
                id = url,
                fileName = "$title.mp4",
                title = title,
                sizeBytes = t.long("time_lapse_video_size")?.takeIf { it > 0 && status == READY },
                durationSeconds = t.long("time_lapse_video_duration")?.takeIf { it > 0 },
                needsRender = status == PICTURES_ONLY,
                taskId = task,
            )
            ElegooTimelapse(task, video, failed = status == FAILED)
        }
}
