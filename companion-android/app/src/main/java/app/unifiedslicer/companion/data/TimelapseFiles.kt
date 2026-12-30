package app.unifiedslicer.companion.data

import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import androidx.annotation.RequiresApi
import androidx.core.content.FileProvider
import app.unifiedslicer.companion.core.model.Timelapse
import app.unifiedslicer.companion.core.net.toHex
import java.io.File
import java.io.IOException
import java.security.MessageDigest

/** Timelapses copied from a printer. They stay in the app's cache until saved; only the newest few are kept. */
object TimelapseFiles {
    private const val KEPT = 4

    private fun dir(context: Context) = File(context.cacheDir, "timelapses").apply { mkdirs() }

    /** Where [video] of the printer [printerKey] belongs; the file exists only once it was copied in full. */
    fun file(context: Context, printerKey: String, video: Timelapse): File {
        val key = "$printerKey\n${video.taskId ?: video.id}\n${video.recordedAt}"
        val folder = MessageDigest.getInstance("SHA-256").digest(key.toByteArray()).toHex().take(16)
        return File(File(dir(context), folder), PrintFiles.safeName(video.fileName))
    }

    /** Runs [copy] into [target] through a temporary file, so a broken-off copy never looks complete. */
    suspend fun fetch(context: Context, target: File, copy: suspend (File) -> Unit) {
        val folder = target.parentFile!!
        dir(context).listFiles().orEmpty().filter { it != folder }.sortedByDescending { it.lastModified() }.drop(KEPT - 1).forEach { it.deleteRecursively() }
        folder.mkdirs()
        val part = File(folder, target.name + ".part")
        try {
            copy(part)
            if (!part.renameTo(target)) throw IOException("Couldn't store the video on the phone")
        } finally {
            part.delete()
        }
    }

    private fun mime(file: File) = if (file.name.endsWith(".avi", ignoreCase = true)) "video/x-msvideo" else "video/mp4"

    /** Older Android versions need a storage permission for the gallery; there, Share saves it. */
    val canSave: Boolean get() = Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q

    /** Puts a copy in the phone's gallery, under Movies / Unified Monitor. */
    @RequiresApi(Build.VERSION_CODES.Q)
    fun saveToGallery(context: Context, file: File) {
        val videos = context.contentResolver
        val values = ContentValues().apply {
            put(MediaStore.Video.Media.DISPLAY_NAME, file.name)
            put(MediaStore.Video.Media.MIME_TYPE, mime(file))
            put(MediaStore.Video.Media.RELATIVE_PATH, Environment.DIRECTORY_MOVIES + "/Unified Monitor")
            put(MediaStore.Video.Media.IS_PENDING, 1)
        }
        val uri: Uri = videos.insert(MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), values)
            ?: throw IOException("Couldn't save the video")
        try {
            (videos.openOutputStream(uri) ?: throw IOException("Couldn't save the video")).use { out -> file.inputStream().use { it.copyTo(out) } }
            videos.update(uri, ContentValues().apply { put(MediaStore.Video.Media.IS_PENDING, 0) }, null, null)
        } catch (e: Exception) {
            videos.delete(uri, null, null) // the unfinished copy just made
            throw e
        }
    }

    fun share(context: Context, file: File) {
        val uri = FileProvider.getUriForFile(context, context.packageName + ".files", file)
        val send = Intent(Intent.ACTION_SEND).setType(mime(file)).putExtra(Intent.EXTRA_STREAM, uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        send.clipData = android.content.ClipData.newRawUri(null, uri)
        context.startActivity(Intent.createChooser(send, null))
    }
}
