package app.unifiedslicer.companion.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.outlined.CheckCircle
import androidx.compose.material.icons.outlined.ErrorOutline
import androidx.compose.material.icons.outlined.NotificationsNone
import androidx.compose.material.icons.outlined.PauseCircle
import androidx.compose.material.icons.outlined.WarningAmber
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarDuration
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.SnackbarResult
import androidx.compose.material3.SwipeToDismissBox
import androidx.compose.material3.SwipeToDismissBoxValue
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.material3.rememberSwipeToDismissBoxState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import app.unifiedslicer.companion.data.AlertKind
import app.unifiedslicer.companion.data.AlertStore
import app.unifiedslicer.companion.data.AppAlert
import app.unifiedslicer.companion.ui.theme.LocalStudio
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import java.util.Calendar

/** Snooze choices: label and when the alert comes back. */
private fun snoozeOptions(now: Long): List<Pair<String, Long>> {
    val morning = Calendar.getInstance().apply {
        timeInMillis = now
        add(Calendar.DAY_OF_YEAR, 1)
        set(Calendar.HOUR_OF_DAY, 8); set(Calendar.MINUTE, 0); set(Calendar.SECOND, 0); set(Calendar.MILLISECOND, 0)
    }.timeInMillis
    return listOf(
        "15 minutes" to now + 15 * 60_000L,
        "1 hour" to now + 60 * 60_000L,
        "4 hours" to now + 4 * 60 * 60_000L,
        "Tomorrow morning" to morning,
    )
}

/**
 * Alerts the app raised, like the phone's own notifications: tap one to open its printer, swipe
 * it away or use ⋮ to clear or snooze it, Clear all under the list. Every clear can be undone.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun AlertsScreen(store: AlertStore, alerts: List<AppAlert>, onOpenPrinter: (String) -> Unit, onBack: () -> Unit) {
    // Snoozed alerts come back on their own; re-check every half minute while the screen is open.
    var now by remember { mutableLongStateOf(System.currentTimeMillis()) }
    LaunchedEffect(Unit) { while (true) { delay(30_000); now = System.currentTimeMillis() } }
    val shown = alerts.filter { it.visible(now) }
    val snoozed = alerts.size - shown.size
    val snackbar = remember { SnackbarHostState() }
    val scope = rememberCoroutineScope()

    fun clear(ids: Set<String>, message: String) {
        val removed = store.remove(ids)
        if (removed.isEmpty()) return
        scope.launch {
            snackbar.currentSnackbarData?.dismiss()
            // Undo puts back exactly what this clear removed, nothing cleared before it.
            if (snackbar.showSnackbar(message, actionLabel = "Undo", duration = SnackbarDuration.Short) == SnackbarResult.ActionPerformed) {
                store.restore(removed)
            }
        }
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("Alerts") },
                navigationIcon = { IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") } },
                colors = TopAppBarDefaults.topAppBarColors(containerColor = MaterialTheme.colorScheme.background),
            )
        },
        snackbarHost = { SnackbarHost(snackbar) },
        containerColor = MaterialTheme.colorScheme.background,
    ) { padding ->
        if (shown.isEmpty()) {
            Column(Modifier.fillMaxSize().padding(padding).padding(32.dp), horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.Center) {
                Icon(Icons.Outlined.NotificationsNone, null, Modifier.size(48.dp), tint = LocalStudio.current.muted)
                Text("You're all caught up", Modifier.padding(top = 12.dp), style = MaterialTheme.typography.titleMedium)
                if (snoozed > 0) Text(
                    if (snoozed == 1) "1 snoozed alert comes back later." else "$snoozed snoozed alerts come back later.",
                    style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted,
                )
            }
            return@Scaffold
        }
        LazyColumn(Modifier.fillMaxSize().padding(padding), contentPadding = PaddingValues(start = 20.dp, end = 20.dp, bottom = 24.dp)) {
            item {
                Text(
                    "Tap an alert to open its printer. Swipe to clear.",
                    Modifier.padding(bottom = 10.dp), style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted,
                )
            }
            items(shown, key = { it.id }) { a ->
                AlertRow(
                    a, now,
                    onOpen = { onOpenPrinter(a.printerKey) },
                    onClear = { clear(setOf(a.id), "Alert cleared") },
                    onSnooze = { until -> store.snooze(a.id, until) },
                )
                HorizontalDivider(color = LocalStudio.current.hairline)
            }
            item {
                OutlinedButton(
                    onClick = { clear(shown.map { it.id }.toSet(), "All alerts cleared") },
                    modifier = Modifier.fillMaxWidth().padding(top = 16.dp),
                ) { Text("Clear all") }
            }
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun AlertRow(a: AppAlert, now: Long, onOpen: () -> Unit, onClear: () -> Unit, onSnooze: (Long) -> Unit) {
    val state = rememberSwipeToDismissBoxState(confirmValueChange = { v ->
        if (v != SwipeToDismissBoxValue.Settled) onClear()
        v != SwipeToDismissBoxValue.Settled
    })
    SwipeToDismissBox(
        state = state,
        backgroundContent = {
            Box(
                Modifier.fillMaxSize().clip(RoundedCornerShape(12.dp)).background(LocalStudio.current.bad.copy(alpha = 0.2f)).padding(horizontal = 20.dp),
                contentAlignment = Alignment.CenterEnd,
            ) { Text("Clear", style = MaterialTheme.typography.labelLarge) }
        },
    ) {
        var menu by remember { mutableStateOf(false) }
        val studio = LocalStudio.current
        val icon = when (a.kind) {
            AlertKind.FINISHED -> Icons.Outlined.CheckCircle
            AlertKind.FAILED -> Icons.Outlined.ErrorOutline
            AlertKind.PAUSED -> Icons.Outlined.PauseCircle
            AlertKind.ERROR -> Icons.Outlined.WarningAmber
        }
        val tint = when (a.kind) {
            AlertKind.FINISHED -> studio.good
            AlertKind.PAUSED -> studio.warn
            AlertKind.FAILED, AlertKind.ERROR -> studio.bad
        }
        Row(
            Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.background).heightIn(min = 64.dp)
                .clickable(onClick = onOpen).padding(vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Icon(icon, null, Modifier.size(22.dp), tint = tint)
            Spacer(Modifier.width(12.dp))
            Column(Modifier.weight(1f)) {
                Text("${a.printerName}: ${a.title}", style = MaterialTheme.typography.bodyMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text(a.text, style = MaterialTheme.typography.bodySmall, color = studio.muted, maxLines = 2, overflow = TextOverflow.Ellipsis)
                Text(formatAgo(a.at, now), style = MaterialTheme.typography.labelSmall, color = studio.muted)
            }
            Box {
                IconButton(onClick = { menu = true }) { Icon(Icons.Filled.MoreVert, "Snooze or clear") }
                DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                    snoozeOptions(now).forEach { (label, until) ->
                        DropdownMenuItem(text = { Text("Snooze $label") }, onClick = { menu = false; onSnooze(until) })
                    }
                    DropdownMenuItem(text = { Text("Clear") }, onClick = { menu = false; onClear() })
                }
            }
        }
    }
}
