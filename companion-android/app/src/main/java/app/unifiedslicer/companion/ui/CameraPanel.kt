package app.unifiedslicer.companion.ui

import android.graphics.BitmapFactory
import androidx.annotation.OptIn
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Videocam
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.outlined.Print
import androidx.compose.material3.IconButton
import androidx.compose.ui.draw.clip
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.media3.common.MediaItem
import androidx.media3.common.PlaybackException
import androidx.media3.common.Player
import androidx.media3.common.util.UnstableApi
import androidx.media3.exoplayer.ExoPlayer
import androidx.media3.exoplayer.rtsp.RtspMediaSource
import androidx.media3.ui.PlayerView
import app.unifiedslicer.companion.core.camera.CameraFeed
import app.unifiedslicer.companion.core.camera.frames
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.net.bambuPrinterSocketFactory
import app.unifiedslicer.companion.data.PrinterRepository
import app.unifiedslicer.companion.ui.theme.LocalStudio
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** The printer's camera, at the top of its page. It connects only after a tap, so opening a printer costs no data. */
@Composable
fun CameraPanel(repo: PrinterRepository, p: PrinterStatus, accent: Color) {
    var watching by rememberSaveable(p.key) { mutableStateOf(false) }
    var attempt by remember { mutableIntStateOf(0) }
    var feed by remember(p.key) { mutableStateOf<CameraFeed?>(null) }
    var error by remember(p.key) { mutableStateOf<String?>(null) }

    LaunchedEffect(p.key, watching, attempt) {
        if (!watching) return@LaunchedEffect
        error = null
        feed = null
        try {
            feed = repo.camera(p) ?: throw java.io.IOException("This printer has no camera the app can show")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            error = e.message ?: e.javaClass.simpleName
        }
    }

    Box(
        Modifier.fillMaxWidth().aspectRatio(16f / 9f).clip(RoundedCornerShape(20.dp)).background(Color(0xFF1F1F23)),
        contentAlignment = Alignment.Center,
    ) {
        if (!watching) {
            Column(horizontalAlignment = Alignment.CenterHorizontally) {
                Icon(Icons.Filled.Videocam, null, Modifier.size(28.dp), tint = LocalStudio.current.muted)
                TextButton(onClick = { watching = true }) { Text("Watch live", color = Color.White) }
            }
            return@Box
        }
        val current = feed
        when {
            error != null -> Column(Modifier.padding(16.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                Text(error.orEmpty(), style = MaterialTheme.typography.bodySmall, color = Color.White)
                TextButton(onClick = { attempt++ }) { Text("Retry", color = accent) }
            }
            current == null -> CircularProgressIndicator(Modifier.size(28.dp), color = accent, strokeWidth = 3.dp)
            current is CameraFeed.BambuRtsp -> RtspView(current.url, current.serial) { error = it }
            else -> FrameView(repo, current, accent) { error = it }
        }
        if (error == null) Row(
            Modifier.align(Alignment.TopStart).padding(12.dp).clip(RoundedCornerShape(50)).background(Color(0xCC0F0F11))
                .padding(horizontal = 10.dp, vertical = 4.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Box(Modifier.size(6.dp).clip(CircleShape).background(Color(0xFFE5484D)))
            Text("  LIVE", style = MaterialTheme.typography.labelSmall, color = Color.White)
        }
        IconButton(
            onClick = { watching = false },
            modifier = Modifier.align(Alignment.TopEnd).padding(4.dp),
        ) { Icon(Icons.Filled.Close, "Stop watching", tint = Color.White) }
    }
}

/** The camera spot for printers the app can't show video from (cloud printers). */
@Composable
fun NoCamera(text: String, accent: Color) {
    Box(
        Modifier.fillMaxWidth().aspectRatio(16f / 9f).clip(RoundedCornerShape(20.dp)).background(Color(0xFF1F1F23)),
        contentAlignment = Alignment.Center,
    ) {
        Column(Modifier.padding(16.dp), horizontalAlignment = Alignment.CenterHorizontally) {
            Icon(Icons.Outlined.Print, null, Modifier.size(36.dp), tint = accent)
            Text(text, Modifier.padding(top = 8.dp), style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted)
        }
    }
}

/** Shows JPEG frames as they arrive. */
@Composable
private fun FrameView(repo: PrinterRepository, feed: CameraFeed, accent: Color, onError: (String) -> Unit) {
    var picture by remember(feed) { mutableStateOf<ImageBitmap?>(null) }
    LaunchedEffect(feed) {
        try {
            frames(repo.http, feed).collect { bytes ->
                val bitmap = withContext(Dispatchers.Default) { BitmapFactory.decodeByteArray(bytes, 0, bytes.size) }
                if (bitmap != null) picture = bitmap.asImageBitmap()
            }
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            onError("Could not reach the camera: " + (e.message ?: e.javaClass.simpleName))
        }
    }
    val shown = picture
    if (shown == null) CircularProgressIndicator(Modifier.size(28.dp), color = accent, strokeWidth = 3.dp)
    else Image(shown, "Printer camera", Modifier.fillMaxSize(), contentScale = ContentScale.Fit)
}

/** Bambu X1 live view: RTSP over TLS with the printer's own certificate, on the local network only. */
@OptIn(UnstableApi::class)
@Composable
private fun RtspView(url: String, serial: String, onError: (String) -> Unit) {
    val context = LocalContext.current
    val player = remember(url) {
        ExoPlayer.Builder(context).build().apply {
            setMediaSource(
                RtspMediaSource.Factory()
                    .setForceUseRtpTcp(true)
                    .setSocketFactory(bambuPrinterSocketFactory(serial))
                    .createMediaSource(MediaItem.fromUri(url))
            )
            volume = 0f
            playWhenReady = true
            prepare()
        }
    }
    DisposableEffect(player) {
        val listener = object : Player.Listener {
            override fun onPlayerError(e: PlaybackException) {
                onError("Could not play the camera: " + (e.cause?.message ?: e.message ?: e.errorCodeName))
            }
        }
        player.addListener(listener)
        onDispose {
            player.removeListener(listener)
            player.release()
        }
    }
    AndroidView(
        factory = { PlayerView(it).apply { useController = false; this.player = player } },
        modifier = Modifier.fillMaxSize(),
    )
}
