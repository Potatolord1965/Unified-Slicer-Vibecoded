package app.unifiedslicer.companion.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.QrCodeScanner
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalUriHandler
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import app.unifiedslicer.companion.core.AccountProblem
import app.unifiedslicer.companion.core.HubSnapshot
import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.data.Settings
import app.unifiedslicer.companion.data.ThemeMode
import app.unifiedslicer.companion.update.Updater
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.color

/** Quick sign-in from the computer, accounts and network printers, then settings. */
@Composable
fun YouScreen(
    accounts: List<Account>,
    snapshot: HubSnapshot?,
    settings: Settings,
    updater: Updater,
    version: String,
    onScan: () -> Unit,
    onAdd: () -> Unit,
    onEdit: (Account) -> Unit,
    onRemove: (Account) -> Unit,
    onBackgroundChanged: (Boolean) -> Unit,
) {
    val studio = LocalStudio.current
    var confirm by remember { mutableStateOf<Account?>(null) }
    Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(horizontal = 20.dp)) {
        Text("You", Modifier.padding(top = 16.dp, bottom = 12.dp), style = MaterialTheme.typography.headlineMedium)

        Panel(Modifier.fillMaxWidth()) {
            Column(Modifier.padding(16.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Box(
                        Modifier.size(44.dp).clip(RoundedCornerShape(14.dp)).background(MaterialTheme.colorScheme.surfaceContainerHigh),
                        contentAlignment = Alignment.Center,
                    ) { Icon(Icons.Filled.QrCodeScanner, null, Modifier.size(22.dp)) }
                    Spacer(Modifier.width(12.dp))
                    Column {
                        Text("Quick sign-in from your computer", style = MaterialTheme.typography.titleSmall)
                        Text(
                            "In Unified Slicer, open Accounts and click Sign in on phone, then scan the code.",
                            style = MaterialTheme.typography.bodySmall, color = studio.muted,
                        )
                    }
                }
                Spacer(Modifier.height(12.dp))
                Button(onClick = onScan, modifier = Modifier.fillMaxWidth().height(48.dp)) { Text("Scan code") }
            }
        }

        val cloud = accounts.filter { it !is LanPrinter }
        val lan = accounts.filterIsInstance<LanPrinter>()
        if (cloud.isNotEmpty()) {
            SectionLabel("Accounts")
            AccountList(cloud, snapshot, onEdit) { confirm = it }
        }
        if (lan.isNotEmpty()) {
            SectionLabel("Printers on your network")
            AccountList(lan, snapshot, onEdit) { confirm = it }
        }
        OutlinedButton(onClick = onAdd, modifier = Modifier.fillMaxWidth().padding(top = 12.dp)) {
            Icon(Icons.Filled.Add, null)
            Spacer(Modifier.width(8.dp))
            Text("Add printer or account")
        }
        Text(
            "Sign-ins and access codes are stored encrypted on this phone only.",
            Modifier.padding(top = 6.dp), style = MaterialTheme.typography.bodySmall, color = studio.muted,
        )

        UpdateSection(updater, version)
        SettingsSection(settings, version, onBackgroundChanged)
        Spacer(Modifier.height(24.dp))
    }
    confirm?.let { a ->
        AlertDialog(
            onDismissRequest = { confirm = null },
            title = { Text("Remove ${a.label}?") },
            text = { Text("Its printers disappear from the app. You can add it again any time.") },
            confirmButton = { TextButton(onClick = { onRemove(a); confirm = null }) { Text("Remove") } },
            dismissButton = { TextButton(onClick = { confirm = null }) { Text("Cancel") } },
        )
    }
}

@Composable
private fun AccountList(list: List<Account>, snapshot: HubSnapshot?, onEdit: (Account) -> Unit, onRemove: (Account) -> Unit) {
    Panel(Modifier.fillMaxWidth()) {
        Column {
            list.forEachIndexed { i, a ->
                AccountRow(a, snapshot, snapshot?.problems?.get(a.id), onEdit) { onRemove(a) }
                if (i < list.lastIndex) HorizontalDivider(Modifier.padding(start = 40.dp), color = LocalStudio.current.hairline)
            }
        }
    }
}

@Composable
private fun AccountRow(a: Account, snapshot: HubSnapshot?, problem: AccountProblem?, onEdit: (Account) -> Unit, onRemove: () -> Unit) {
    var menu by remember { mutableStateOf(false) }
    val studio = LocalStudio.current
    val count = snapshot?.printers?.count { it.accountId == a.id } ?: 0
    Row(
        Modifier.fillMaxWidth().let { if (problem?.signInExpired == true) it.clickable { onEdit(a) } else it }
            .padding(start = 16.dp, top = 12.dp, bottom = 12.dp, end = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        BrandDot(a.brand.color(), 10)
        Spacer(Modifier.width(14.dp))
        Column(Modifier.weight(1f)) {
            Text(a.label, style = MaterialTheme.typography.bodyLarge)
            val status = when {
                problem?.signInExpired == true -> "Sign-in expired · Tap to sign in again"
                problem != null -> problem.message
                a is LanPrinter -> a.kindLabel
                else -> "${a.kindLabel} · " + if (count == 1) "1 printer" else "$count printers"
            }
            Text(status, style = MaterialTheme.typography.bodySmall, maxLines = 2, color = if (problem != null) studio.warn else studio.muted)
        }
        Box {
            IconButton(onClick = { menu = true }) { Icon(Icons.Filled.MoreVert, "More for ${a.label}") }
            DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                DropdownMenuItem(text = { Text(if (a is LanPrinter) "Edit" else "Sign in again") }, onClick = { menu = false; onEdit(a) })
                DropdownMenuItem(text = { Text("Remove") }, onClick = { menu = false; onRemove() })
            }
        }
    }
}

@Composable
private fun SettingsSection(settings: Settings, version: String, onBackgroundChanged: (Boolean) -> Unit) {
    val theme by settings.theme.collectAsStateWithLifecycle()
    val notifications by settings.notifications.collectAsStateWithLifecycle()
    val liveProgress by settings.liveProgress.collectAsStateWithLifecycle()
    val background by settings.backgroundChecks.collectAsStateWithLifecycle()
    val refresh by settings.refreshSeconds.collectAsStateWithLifecycle()
    val studio = LocalStudio.current
    val uriHandler = LocalUriHandler.current
    var showLicenses by remember { mutableStateOf(false) }

    SectionLabel("Notifications")
    Panel(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(horizontal = 16.dp)) {
            ToggleRow("Print finished, failed or paused", "Also listed under Alerts.", notifications) { settings.setNotifications(it) }
            HorizontalDivider(color = studio.hairline)
            ToggleRow("Progress while printing", "An ongoing notification with the progress and when it was last checked.", liveProgress, enabled = notifications) {
                settings.setLiveProgress(it)
            }
            HorizontalDivider(color = studio.hairline)
            ToggleRow(
                "Check while the app is closed",
                "Every 15 minutes, Android's shortest interval. Live updates run only while Printers or a printer is on screen.",
                background,
            ) { settings.setBackgroundChecks(it); onBackgroundChanged(it) }
        }
    }

    SectionLabel("While the app is open")
    Panel(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            Text("Refresh every", style = MaterialTheme.typography.bodyMedium)
            Row(Modifier.padding(top = 8.dp)) {
                listOf(5, 10, 30, 60).forEach { s ->
                    Chip("${s}s", selected = refresh == s, modifier = Modifier.weight(1f).padding(end = 6.dp)) { settings.setRefreshSeconds(s) }
                }
            }
            Text("Appearance", Modifier.padding(top = 16.dp), style = MaterialTheme.typography.bodyMedium)
            Row(Modifier.padding(top = 8.dp)) {
                listOf(ThemeMode.DARK to "Dark", ThemeMode.LIGHT to "Light", ThemeMode.SYSTEM to "System").forEach { (m, l) ->
                    Chip(l, selected = theme == m, modifier = Modifier.weight(1f).padding(end = 6.dp)) { settings.setTheme(m) }
                }
            }
        }
    }

    SectionLabel("About")
    Text("Unified Monitor $version", style = MaterialTheme.typography.bodyMedium)
    Text(
        "Companion to Unified Slicer. Watches Bambu Lab, Elegoo, Creality and Markforged printers plus Klipper, OctoPrint and PrusaLink on your network, and sends sliced files to Elegoo, Creality and network printers.",
        style = MaterialTheme.typography.bodySmall, color = studio.muted,
    )
    Text(
        "Unofficial free software, provided as is, with no warranty. Not affiliated with or endorsed by Bambu Lab, Elegoo, Creality, Markforged or Snapmaker; their names and trademarks belong to their owners. Cloud features are unofficial and used at your own risk. Never leave a printer unattended.",
        style = MaterialTheme.typography.bodySmall, color = studio.muted,
        modifier = Modifier.padding(top = 8.dp),
    )
    Row(Modifier.padding(top = 4.dp)) {
        TextButton(onClick = { uriHandler.openUri(SOURCE_URL) }) { Text("Source code") }
        TextButton(onClick = { uriHandler.openUri(PRIVACY_URL) }) { Text("Privacy") }
        TextButton(onClick = { showLicenses = true }) { Text("Licenses") }
    }

    if (showLicenses) {
        val context = LocalContext.current
        val text = remember { context.assets.open("open_source_licenses.txt").bufferedReader().use { it.readText() } }
        AlertDialog(
            onDismissRequest = { showLicenses = false },
            confirmButton = { TextButton(onClick = { showLicenses = false }) { Text("Close") } },
            title = { Text("Open-source licenses") },
            text = { Text(text, style = MaterialTheme.typography.bodySmall, modifier = Modifier.verticalScroll(rememberScrollState())) },
        )
    }
}

private const val SOURCE_URL = "https://github.com/Potatolord1965/Unified-Slicer-Vibecoded/tree/main/companion-android"
private const val PRIVACY_URL = "https://github.com/Potatolord1965/Unified-Slicer-Vibecoded/blob/main/PRIVACY.md"

@Composable
private fun ToggleRow(title: String, subtitle: String, checked: Boolean, enabled: Boolean = true, onChange: (Boolean) -> Unit) {
    Row(Modifier.fillMaxWidth().padding(vertical = 12.dp), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.bodyLarge)
            Text(subtitle, style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted)
        }
        Spacer(Modifier.width(12.dp))
        Switch(checked = checked, onCheckedChange = onChange, enabled = enabled)
    }
}
