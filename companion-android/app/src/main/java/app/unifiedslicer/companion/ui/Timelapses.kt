package app.unifiedslicer.companion.ui

import android.net.Uri
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.outlined.PlayCircle
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import androidx.media3.common.MediaItem
import androidx.media3.common.PlaybackException
import androidx.media3.common.Player
import androidx.media3.exoplayer.ExoPlayer
import androidx.media3.ui.PlayerView
import app.unifiedslicer.companion.core.model.Timelapse
import app.unifiedslicer.companion.data.TimelapseFiles
import app.unifiedslicer.companion.ui.theme.LocalStudio
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

/** What the Timelapses section needs from the printer behind it. */
class TimelapseAccess(
    val load: suspend () -> List<Timelapse>,
    /** Gives the video as a file on the phone, copying it when needed; reports the percentage and step. */
    val fetch: suspend (Timelapse, onProgress: (Int?, String?) -> Unit) -> File,
)

/** Timelapses on the printer, newest first. A tap copies one to the phone and plays it. */
@Composable
fun TimelapseList(access: TimelapseAccess, accent: Color) {
    var wanted by remember { mutableStateOf<Timelapse?>(null) }
    var ready by remember { mutableStateOf<File?>(null) }
    LoadList(access.load, "No timelapses on the printer.") { video ->
        Row(Modifier.fillMaxWidth().clickable { wanted = video }.padding(vertical = 12.dp), verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                val date = video.recordedAt?.let(::formatDate)
                Text(video.title ?: date ?: video.fileName, style = MaterialTheme.typography.bodyLarge, maxLines = 2, overflow = TextOverflow.Ellipsis)
                val meta = listOfNotNull(
                    date.takeIf { video.title != null },
                    video.durationSeconds?.let { "%d:%02d".format(it / 60, it % 60) },
                    video.sizeBytes?.let(::formatSize),
                    if (video.needsRender) "The printer makes the video when you open it" else null,
                )
                if (meta.isNotEmpty()) Text(meta.joinToString(" · "), style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted)
            }
            Spacer(Modifier.width(12.dp))
            Icon(Icons.Outlined.PlayCircle, "Play", tint = LocalStudio.current.muted)
        }
    }
    wanted?.let { video ->
        FetchDialog(video, access, accent, onReady = { ready = it; wanted = null }, onClose = { wanted = null })
    }
    ready?.let { PlayerDialog(it) { ready = null } }
}

/** Copies [video] while it is open; closing it stops the copy. */
@Composable
private fun FetchDialog(video: Timelapse, access: TimelapseAccess, accent: Color, onReady: (File) -> Unit, onClose: () -> Unit) {
    var percent by remember { mutableStateOf<Int?>(null) }
    var step by remember { mutableStateOf("Connecting to the printer…") }
    var error by remember { mutableStateOf<String?>(null) }
    LaunchedEffect(video) {
        try {
            onReady(access.fetch(video) { p, s ->
                // A new step without a percentage starts over.
                if (p != null || s != null) percent = p
                if (s != null) step = s
            })
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            error = e.message ?: e.javaClass.simpleName
        }
    }
    AlertDialog(
        // Only the button closes it, so a stray tap doesn't stop a long copy.
        onDismissRequest = { if (error != null) onClose() },
        title = { Text(if (error == null) "Getting the timelapse" else "Couldn't get the timelapse") },
        text = {
            Column {
                Text(error ?: step)
                if (error == null) {
                    Spacer(Modifier.height(16.dp))
                    val p = percent
                    if (p == null || p == 0) LinearProgressIndicator(Modifier.fillMaxWidth(), color = accent, trackColor = LocalStudio.current.hairline)
                    else AccentProgress(p, accent)
                }
            }
        },
        confirmButton = { TextButton(onClick = onClose) { Text(if (error == null) "Cancel" else "OK") } },
    )
}

@Composable
private fun PlayerDialog(file: File, onClose: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var note by remember { mutableStateOf<String?>(null) }
    var saved by remember { mutableStateOf(false) }
    Dialog(onClose, DialogProperties(usePlatformDefaultWidth = false)) {
        Column(Modifier.fillMaxSize().background(Color.Black).safeDrawingPadding()) {
            Row(Modifier.fillMaxWidth().padding(start = 16.dp), verticalAlignment = Alignment.CenterVertically) {
                Text(file.name, Modifier.weight(1f), color = Color.White, style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                IconButton(onClick = onClose) { Icon(Icons.Filled.Close, "Close", tint = Color.White) }
            }
            Box(Modifier.weight(1f).fillMaxWidth(), contentAlignment = Alignment.Center) {
                VideoView(file) { note = "This phone can't play the video here. You can still save or share it." }
            }
            note?.let { Text(it, Modifier.fillMaxWidth().padding(horizontal = 16.dp), color = Color.White, textAlign = TextAlign.Center, style = MaterialTheme.typography.bodyMedium) }
            Row(Modifier.fillMaxWidth().padding(8.dp), horizontalArrangement = Arrangement.SpaceEvenly) {
                if (TimelapseFiles.canSave) TextButton(enabled = !saved, onClick = {
                    saved = true
                    scope.launch {
                        note = try {
                            withContext(Dispatchers.IO) { TimelapseFiles.saveToGallery(context, file) }
                            "Saved to your gallery"
                        } catch (e: CancellationException) {
                            throw e
                        } catch (e: Exception) {
                            saved = false
                            e.message ?: "Couldn't save the video"
                        }
                    }
                }) { Text("Save", color = Color.White) }
                TextButton(onClick = { TimelapseFiles.share(context, file) }) { Text("Share", color = Color.White) }
            }
        }
    }
}

@Composable
private fun VideoView(file: File, onError: () -> Unit) {
    val context = LocalContext.current
    val player = remember(file) {
        ExoPlayer.Builder(context).build().apply {
            setMediaItem(MediaItem.fromUri(Uri.fromFile(file)))
            playWhenReady = true
            prepare()
        }
    }
    DisposableEffect(player) {
        val listener = object : Player.Listener {
            override fun onPlayerError(error: PlaybackException) = onError()
        }
        player.addListener(listener)
        onDispose {
            player.removeListener(listener)
            player.release()
        }
    }
    AndroidView(factory = { PlayerView(it).apply { this.player = player } }, modifier = Modifier.fillMaxSize())
}
