package app.unifiedslicer.companion.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import app.unifiedslicer.companion.update.UpdateInfo
import app.unifiedslicer.companion.update.UpdateState
import app.unifiedslicer.companion.update.Updater
import app.unifiedslicer.companion.ui.theme.LocalStudio
import kotlinx.coroutines.delay

private fun UpdateState.info(): UpdateInfo? = when (this) {
    is UpdateState.Available -> info
    is UpdateState.Downloading -> info
    is UpdateState.Ready -> info
    is UpdateState.Installing -> info
    is UpdateState.Failed -> info
    else -> null
}

/** Shown above the printers while a newer build is waiting. */
@Composable
fun UpdateBanner(updater: Updater, modifier: Modifier = Modifier) {
    val state by updater.state.collectAsStateWithLifecycle()
    val info = state.info() ?: return
    Panel(modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) { UpdateBody(updater, state, info) }
    }
}

/** The You tab's App updates card: status, Install, and Check now. */
@Composable
fun UpdateSection(updater: Updater, version: String) {
    val state by updater.state.collectAsStateWithLifecycle()
    val studio = LocalStudio.current
    SectionLabel("App updates")
    Panel(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            val info = state.info()
            if (info != null) {
                UpdateBody(updater, state, info)
            } else {
                Text(
                    when {
                        !updater.enabled -> "This is a test build. Install the app from the companion-latest release to get updates."
                        state is UpdateState.Checking -> "Checking…"
                        state is UpdateState.UpToDate -> "Unified Monitor $version is up to date."
                        else -> "Unified Monitor $version. The app checks for updates on its own and downloads them on Wi-Fi."
                    },
                    style = MaterialTheme.typography.bodyMedium,
                )
                if (updater.enabled) {
                    OutlinedButton(
                        onClick = { updater.checkNow() },
                        enabled = state !is UpdateState.Checking,
                        modifier = Modifier.padding(top = 10.dp),
                    ) { Text("Check now") }
                }
            }
            if (state is UpdateState.Failed && info == null) {
                Text((state as UpdateState.Failed).message, Modifier.padding(top = 6.dp), style = MaterialTheme.typography.bodySmall, color = studio.bad)
            }
        }
    }
}

@Composable
private fun UpdateBody(updater: Updater, state: UpdateState, info: UpdateInfo) {
    val studio = LocalStudio.current
    // Android can drop its install question without an answer, e.g. when the app is left at that moment.
    var stuck by remember { mutableStateOf(false) }
    val installing = state is UpdateState.Installing
    LaunchedEffect(installing) {
        stuck = false
        if (installing) {
            delay(30_000)
            stuck = true
        }
    }
    Row(verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text("Update ${info.versionName} available", style = MaterialTheme.typography.titleSmall)
            Text(
                when (state) {
                    is UpdateState.Downloading -> "Downloading… ${state.percent}%"
                    is UpdateState.Installing -> "Installing. The app closes; open it again when it's done."
                    is UpdateState.Ready -> "Downloaded and ready to install."
                    is UpdateState.Failed -> state.message
                    else -> "Installing closes the app for a moment."
                },
                style = MaterialTheme.typography.bodySmall,
                color = if (state is UpdateState.Failed) studio.bad else studio.muted,
            )
        }
        Spacer(Modifier.width(12.dp))
        Button(
            onClick = { updater.startInstall(info) },
            enabled = state !is UpdateState.Downloading && (!installing || stuck),
        ) { Text(if (state is UpdateState.Failed || stuck) "Try again" else "Install") }
    }
    if (state is UpdateState.Downloading) {
        Spacer(Modifier.height(10.dp))
        AccentProgress(state.percent, MaterialTheme.colorScheme.primary)
    }
}
