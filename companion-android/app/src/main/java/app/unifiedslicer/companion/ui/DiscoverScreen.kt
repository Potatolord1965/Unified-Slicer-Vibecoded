package app.unifiedslicer.companion.ui

import android.content.Context
import android.content.Intent
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.UploadFile
import androidx.compose.material3.Button
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import app.unifiedslicer.companion.core.search.ModelHit
import app.unifiedslicer.companion.core.search.ModelSearch
import app.unifiedslicer.companion.core.search.ModelSite
import app.unifiedslicer.companion.data.SendState
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.color

/** Cloud storage apps whose own file chooser other apps can open directly. */
private val CLOUD_APPS = listOf(
    "com.google.android.apps.docs", // Google Drive
    "com.microsoft.skydrive", // OneDrive
    "com.dropbox.android",
    "com.box.android",
    "mega.privacy.android.app",
    "com.pcloud.pcloud",
    "me.proton.android.drive",
    "com.nextcloud.client",
)

/** A cloud storage app on the phone that can hand the app a file: its name and package. */
data class CloudApp(val name: String, val packageName: String)

/** The chooser intent for [packageName]: that app's own "pick a file" screen. */
fun cloudPickIntent(packageName: String): Intent =
    Intent(Intent.ACTION_GET_CONTENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE).setPackage(packageName)

/**
 * The cloud storage apps installed here that answer a file request themselves, so a chip opens
 * that app straight away. Others (and anything that is not storage) are left to Choose file.
 */
fun installedCloudApps(context: Context): List<CloudApp> = CLOUD_APPS.mapNotNull { pkg ->
    runCatching {
        val pm = context.packageManager
        if (pm.queryIntentActivities(cloudPickIntent(pkg), 0).isEmpty()) return@runCatching null
        CloudApp(pm.getApplicationLabel(pm.getApplicationInfo(pkg, 0)).toString(), pkg)
    }.getOrNull()
}

@Composable
fun DiscoverScreen(
    send: SendState?,
    search: ModelSearch,
    onOpenModel: (ModelHit) -> Unit,
    onOpenSite: (ModelSite) -> Unit,
    onPickFile: () -> Unit,
    onPickFrom: (CloudApp) -> Unit,
    onShowSend: () -> Unit,
) {
    val found by search.state.collectAsStateWithLifecycle()
    Column(Modifier.fillMaxSize()) {
        Text("Discover", Modifier.padding(start = 20.dp, top = 16.dp, bottom = 12.dp), style = MaterialTheme.typography.headlineMedium)
        ModelSearchField(found?.query, onSearch = search::search, onClear = search::clear, Modifier.padding(start = 20.dp, end = 20.dp, bottom = 12.dp))
        val results = found
        if (results != null) ModelResults(results, search, onOpenModel)
        else DiscoverHome(send, onOpenSite, onPickFile, onPickFrom, onShowSend)
    }
}

/** What Discover shows until something is searched for. */
@Composable
private fun DiscoverHome(
    send: SendState?,
    onOpenSite: (ModelSite) -> Unit,
    onPickFile: () -> Unit,
    onPickFrom: (CloudApp) -> Unit,
    onShowSend: () -> Unit,
) {
    val studio = LocalStudio.current
    val context = LocalContext.current
    val drives = remember { installedCloudApps(context) }
    Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(horizontal = 20.dp)) {
        if (send != null) {
            Panel(Modifier.fillMaxWidth().padding(bottom = 12.dp), onClick = onShowSend) {
                Column(Modifier.padding(16.dp)) {
                    Text("${send.file} → ${send.printer}", style = MaterialTheme.typography.bodyMedium, maxLines = 1)
                    Spacer(Modifier.height(8.dp))
                    AccentProgress(send.percent, if (send.error != null) studio.bad else studio.good)
                    Spacer(Modifier.height(6.dp))
                    Text(send.error ?: send.status, style = MaterialTheme.typography.bodySmall, color = studio.muted)
                }
            }
        }
        Panel(Modifier.fillMaxWidth()) {
            Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Box(
                        Modifier.size(44.dp).clip(RoundedCornerShape(14.dp)).background(MaterialTheme.colorScheme.surfaceContainerHigh),
                        contentAlignment = Alignment.Center,
                    ) { Icon(Icons.Outlined.UploadFile, null, Modifier.size(22.dp)) }
                    Spacer(Modifier.width(12.dp))
                    Column {
                        Text("Print a file from your phone", style = MaterialTheme.typography.titleSmall)
                        Text("Pick a .gcode or .3mf from your phone or a cloud service, then choose a printer.",
                            style = MaterialTheme.typography.bodySmall, color = studio.muted)
                    }
                }
                Button(onClick = onPickFile, modifier = Modifier.fillMaxWidth().height(48.dp)) { Text("Choose file") }
                if (drives.isNotEmpty()) {
                    Text("Or import from", style = MaterialTheme.typography.bodySmall, color = studio.muted)
                    Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        drives.forEach { app ->
                            val shape = RoundedCornerShape(50)
                            Box(
                                Modifier.heightIn(min = 36.dp).clip(shape).background(MaterialTheme.colorScheme.surfaceContainerHigh)
                                    .border(1.dp, studio.hairline, shape)
                                    .clickable(role = Role.Button, onClickLabel = "Choose a file from ${app.name}") { onPickFrom(app) }
                                    .padding(horizontal = 12.dp),
                                contentAlignment = Alignment.Center,
                            ) { Text(app.name, style = MaterialTheme.typography.labelMedium) }
                        }
                    }
                }
            }
        }
        SectionLabel("Find models")
        ModelSite.entries.chunked(2).forEach { row ->
            Row(Modifier.fillMaxWidth().padding(bottom = 10.dp), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                row.forEach { site ->
                    Panel(Modifier.weight(1f).heightIn(min = 96.dp), onClick = { onOpenSite(site) }) {
                        Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                            BrandDot(site.brand.color(), 10)
                            Text(site.title, style = MaterialTheme.typography.titleSmall)
                            Text(site.subtitle, style = MaterialTheme.typography.bodySmall, color = studio.muted)
                        }
                    }
                }
                if (row.size == 1) Spacer(Modifier.weight(1f))
            }
        }
        Spacer(Modifier.height(24.dp))
    }
}
