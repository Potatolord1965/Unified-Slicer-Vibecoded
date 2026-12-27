package app.unifiedslicer.companion.ui

import android.content.Context
import android.content.Intent
import android.provider.DocumentsContract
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
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.data.SendState
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.color

/** Model sites that offer printer-ready files, opened inside the app. */
enum class ModelSite(val title: String, val subtitle: String, val url: String, val brand: Brand) {
    MAKERWORLD("MakerWorld", "Print hands the job to Bambu Handy", "https://makerworld.com/", Brand.BAMBU),
    NEXPRINT("Nexprint", "Download a sliced file to print it", "https://www.nexprint.com/", Brand.ELEGOO),
    CREALITY("Creality Cloud", "Download a sliced file to print it", "https://www.crealitycloud.com/", Brand.CREALITY),
}

/** Providers that are part of Android itself rather than a cloud drive. */
private val SYSTEM_PROVIDERS = setOf(
    "com.android.externalstorage.documents", "com.android.providers.downloads.documents",
    "com.android.providers.media.documents", "com.android.providers.media.photopicker",
)

/**
 * Cloud drives installed on the phone that offer their files to other apps (Google Drive,
 * OneDrive, Dropbox, …), by name. Any of them can be opened from Android's file picker.
 */
fun installedCloudDrives(context: Context): List<String> = runCatching {
    context.packageManager.queryIntentContentProviders(Intent(DocumentsContract.PROVIDER_INTERFACE), 0)
        .mapNotNull { info ->
            val p = info.providerInfo ?: return@mapNotNull null
            if (p.authority in SYSTEM_PROVIDERS || p.packageName == context.packageName) return@mapNotNull null
            p.loadLabel(context.packageManager)?.toString()?.takeIf { it.isNotBlank() }
        }
        .distinct()
        .sorted()
}.getOrDefault(emptyList())

@Composable
fun DiscoverScreen(send: SendState?, onOpenSite: (ModelSite) -> Unit, onPickFile: () -> Unit, onShowSend: () -> Unit) {
    val studio = LocalStudio.current
    val context = LocalContext.current
    val drives = remember { installedCloudDrives(context) }
    Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(horizontal = 20.dp)) {
        Text("Discover", Modifier.padding(top = 16.dp, bottom = 12.dp), style = MaterialTheme.typography.headlineMedium)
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
                        drives.forEach { name ->
                            val shape = RoundedCornerShape(50)
                            Box(
                                Modifier.heightIn(min = 36.dp).clip(shape).background(MaterialTheme.colorScheme.surfaceContainerHigh)
                                    .border(1.dp, studio.hairline, shape)
                                    // Android's picker lists every drive; pick the file there.
                                    .clickable(role = Role.Button, onClickLabel = "Choose a file from $name", onClick = onPickFile)
                                    .padding(horizontal = 12.dp),
                                contentAlignment = Alignment.Center,
                            ) { Text(name, style = MaterialTheme.typography.labelMedium) }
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
