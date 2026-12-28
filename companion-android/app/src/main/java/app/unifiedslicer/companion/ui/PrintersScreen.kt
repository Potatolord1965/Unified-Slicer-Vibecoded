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
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.outlined.ErrorOutline
import androidx.compose.material.icons.outlined.Notifications
import androidx.compose.material.icons.outlined.PauseCircle
import androidx.compose.material3.Button
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.pulltorefresh.PullToRefreshBox
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import app.unifiedslicer.companion.R
import app.unifiedslicer.companion.core.HubSnapshot
import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.ui.theme.LocalStudio
import kotlinx.coroutines.delay

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PrintersScreen(
    accounts: List<Account>,
    snapshot: HubSnapshot?,
    refreshing: Boolean,
    pinned: List<String>,
    alertCount: Int,
    onRefresh: () -> Unit,
    onOpen: (String) -> Unit,
    onTogglePin: (String) -> Unit,
    onAdd: () -> Unit,
    onAlerts: () -> Unit,
    onAccounts: () -> Unit,
    onSignIn: (Account) -> Unit,
    pinnedActions: (PrinterStatus) -> PinnedCardActions,
) {
    Column(Modifier.fillMaxSize()) {
        Row(Modifier.fillMaxWidth().padding(start = 20.dp, end = 8.dp, top = 8.dp), verticalAlignment = Alignment.CenterVertically) {
            Text("Printers", Modifier.weight(1f), style = MaterialTheme.typography.headlineMedium)
            Box {
                IconButton(onClick = onAlerts) { Icon(Icons.Outlined.Notifications, if (alertCount > 0) "Alerts, $alertCount new" else "Alerts") }
                if (alertCount > 0) Box(
                    Modifier.align(Alignment.TopEnd).offset(x = (-8).dp, y = 8.dp).size(9.dp).clip(CircleShape).background(LocalStudio.current.bad),
                )
            }
            IconButton(onClick = onAdd) { Icon(Icons.Filled.Add, "Add printer or account") }
        }
        if (accounts.isEmpty()) {
            EmptyState(onAdd)
            return@Column
        }
        val printers = homeOrder(snapshot?.printers.orEmpty(), pinned)
        val problems = snapshot?.problems.orEmpty().values.toList()
        val stopped = printers.filter { it.state == PrinterState.PAUSED || it.state == PrinterState.FAILED }
        val muted = LocalStudio.current.muted
        // Only a refresh the user pulled shows the spinner, not the automatic ones. A pull that finds
        // one running ends with that one; the delay leaves a pulled one time to start.
        var pulled by remember { mutableStateOf(false) }
        LaunchedEffect(pulled, refreshing) {
            if (pulled && !refreshing) {
                delay(500)
                pulled = false
            }
        }
        PullToRefreshBox(isRefreshing = pulled, onRefresh = { pulled = true; onRefresh() }, modifier = Modifier.fillMaxSize()) {
            LazyColumn(
                Modifier.fillMaxSize(),
                contentPadding = PaddingValues(start = 20.dp, end = 20.dp, top = 4.dp, bottom = 24.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                item {
                    val active = printers.count { it.state.active && it.state != PrinterState.PAUSED }
                    val online = printers.count { it.state != PrinterState.OFFLINE }
                    Text(
                        when {
                            snapshot == null -> "Connecting…"
                            else -> (if (active == 1) "1 printing" else "$active printing") +
                                " · $online of ${printers.size} online · updated ${formatAgo(snapshot.at)}"
                        },
                        style = MaterialTheme.typography.bodySmall, color = muted,
                    )
                }
                items(stopped, key = { "stopped-" + it.key }) { p ->
                    Banner(
                        title = if (p.state == PrinterState.PAUSED) "${p.name} is paused" else "${p.name}: print stopped",
                        text = p.alert ?: p.stage ?: "Tap to open the printer",
                        warn = true,
                        onClick = { onOpen(p.key) },
                    )
                }
                items(problems, key = { "problem-" + it.accountId }) { pr ->
                    val account = accounts.firstOrNull { it.id == pr.accountId }
                    val name = account?.let { "${it.kindLabel} (${it.label})" } ?: "Account"
                    Banner(
                        title = name,
                        text = if (pr.signInExpired) "Sign-in expired · Tap to sign in again" else pr.message,
                        warn = pr.signInExpired,
                        onClick = if (pr.signInExpired && account != null) ({ onSignIn(account) }) else onAccounts,
                    )
                }
                val (top, others) = printers.partition { it.key in pinned }
                if (top.isNotEmpty()) item { SectionLabel("Pinned") }
                items(top, key = { it.key }) { p ->
                    PinnedPrinterCard(p, pinnedActions(p), onClick = { onOpen(p.key) }, onUnpin = { onTogglePin(p.key) })
                }
                if (top.isNotEmpty() && others.isNotEmpty()) item { SectionLabel("Other printers") }
                items(others, key = { it.key }) { p ->
                    PrinterCard(p, pinned = false, onClick = { onOpen(p.key) }, onLongClick = { onTogglePin(p.key) })
                }
                if (snapshot != null && printers.isEmpty() && problems.isEmpty()) item {
                    Text("No printers found on your accounts yet.", Modifier.padding(top = 24.dp), color = muted)
                }
                if (printers.size > 1 && pinned.isEmpty()) item {
                    Text("Long-press a printer to pin it to the top with a bigger card.", Modifier.padding(top = 4.dp), style = MaterialTheme.typography.bodySmall, color = muted)
                }
            }
        }
    }
}

@Composable
private fun Banner(title: String, text: String, warn: Boolean, onClick: () -> Unit) {
    val studio = LocalStudio.current
    val tint = if (warn) studio.warn else studio.muted
    Box(
        Modifier.fillMaxWidth().clip(RoundedCornerShape(16.dp)).background(tint.copy(alpha = 0.14f))
            .clickable(onClick = onClick),
    ) {
        Row(Modifier.padding(14.dp), verticalAlignment = Alignment.CenterVertically) {
            Icon(if (warn) Icons.Outlined.PauseCircle else Icons.Outlined.ErrorOutline, null, tint = tint)
            Spacer(Modifier.width(12.dp))
            Column {
                Text(title, style = MaterialTheme.typography.bodyMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text(text, style = MaterialTheme.typography.bodySmall, color = studio.muted, maxLines = 2)
            }
        }
    }
}

@Composable
private fun EmptyState(onAdd: () -> Unit) {
    Column(
        Modifier.fillMaxSize().padding(32.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
    ) {
        Icon(painterResource(R.drawable.ic_logo), null, Modifier.size(72.dp), tint = MaterialTheme.colorScheme.onBackground)
        Spacer(Modifier.height(24.dp))
        Text("All your printers, one place", style = MaterialTheme.typography.titleLarge, textAlign = TextAlign.Center)
        Spacer(Modifier.height(8.dp))
        Text(
            "Scan the code in Unified Slicer on your computer to bring every account over, or add a printer yourself.",
            style = MaterialTheme.typography.bodyMedium, color = LocalStudio.current.muted, textAlign = TextAlign.Center,
        )
        Spacer(Modifier.height(24.dp))
        Button(onClick = onAdd) { Text("Add printer or account") }
    }
}
