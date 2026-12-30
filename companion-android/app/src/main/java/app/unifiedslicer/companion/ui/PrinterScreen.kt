package app.unifiedslicer.companion.ui

import kotlin.math.roundToInt
import app.unifiedslicer.companion.core.model.Temperature
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.PushPin
import androidx.compose.material.icons.outlined.PushPin
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.PrinterFile
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.source.Control
import app.unifiedslicer.companion.core.source.PrinterCommand
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.NumberStyle
import app.unifiedslicer.companion.ui.theme.color

private enum class Section(val label: String) { OVERVIEW("Overview"), CONTROLS("Controls"), FILAMENT("Filament"), FILES("Files"), HISTORY("History"), TIMELAPSES("Timelapses") }

/** What the printer page can show besides status; null entries are hidden. */
class PrinterPageExtras(
    val camera: (@Composable () -> Unit)?,
    /** Why there is no camera, shown in its place. */
    val noCamera: String,
    val files: (suspend () -> List<PrinterFile>)?,
    val printFile: suspend (PrinterFile) -> String?,
    val history: (suspend () -> List<PastPrint>)?,
    /** Opens the app that can skip objects of this print. */
    val skipObjects: (() -> Unit)?,
    val timelapses: TimelapseAccess?,
    /** What Print again does for a past print; null when it can't be started again. */
    val onPrintAgain: (PastPrint) -> (() -> Unit)?,
)

/** One printer: camera on top, a control row, then Overview · Controls · Filament · Files · History · Timelapses. */
@Composable
fun PrinterScreen(
    p: PrinterStatus?,
    /** Shown instead of the page while [p] is null. */
    missing: String,
    controls: Set<Control>,
    /** Opened by Stop on the notification: asks right away. */
    askStop: Boolean,
    pinned: Boolean,
    extras: PrinterPageExtras,
    /** Sends a command; returns why it failed, or null. */
    onCommand: suspend (PrinterCommand) -> String?,
    onTogglePin: () -> Unit,
    onBack: () -> Unit,
) {
    val studio = LocalStudio.current
    Column(Modifier.fillMaxSize().statusBarsPadding()) {
        Row(Modifier.fillMaxWidth().padding(end = 12.dp, top = 4.dp), verticalAlignment = Alignment.CenterVertically) {
            IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back to Printers") }
            Column(Modifier.weight(1f)) {
                Text(p?.name ?: "Printer", style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                if (p != null) Text(
                    listOf(p.model.ifEmpty { p.brand.label }, p.via).joinToString(" · "),
                    style = MaterialTheme.typography.bodySmall, color = studio.muted, maxLines = 1, overflow = TextOverflow.Ellipsis,
                )
            }
            if (p != null) {
                IconButton(onClick = onTogglePin) {
                    Icon(if (pinned) Icons.Filled.PushPin else Icons.Outlined.PushPin, if (pinned) "Unpin" else "Pin to top", tint = studio.muted)
                }
                StateBadge(p.state, p.brand.color())
            }
        }
        if (p == null) {
            Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                Text(missing, Modifier.padding(horizontal = 32.dp), color = studio.muted, textAlign = TextAlign.Center)
            }
            return@Column
        }
        val accent = p.brand.color()
        val commands = rememberCommandRunner(p.key, onCommand)
        val sections = buildList {
            add(Section.OVERVIEW)
            if (controls.any { it != Control.PAUSE && it != Control.RESUME && it != Control.STOP }) add(Section.CONTROLS)
            if (p.filament.isNotEmpty()) add(Section.FILAMENT)
            if (extras.files != null) add(Section.FILES)
            if (extras.history != null) add(Section.HISTORY)
            if (extras.timelapses != null) add(Section.TIMELAPSES)
        }
        // By name: a section that comes or goes moves the others.
        var selected by rememberSaveable(p.key) { mutableStateOf(Section.OVERVIEW.name) }
        val section = sections.firstOrNull { it.name == selected } ?: Section.OVERVIEW
        Column(Modifier.fillMaxSize().navigationBarsPadding().imePadding().verticalScroll(rememberScrollState()).padding(horizontal = 20.dp)) {
            Spacer(Modifier.height(8.dp))
            val camera = extras.camera
            if (camera != null) camera() else NoCamera(extras.noCamera, accent)
            Spacer(Modifier.height(12.dp))
            ControlRow(p, controls, commands, askStop)
            extras.skipObjects?.let {
                Spacer(Modifier.height(8.dp))
                SkipObjectsRow(it)
            }
            Spacer(Modifier.height(12.dp))
            if (sections.size > 1) {
                PillTabs(sections.map { it.label }, sections.indexOf(section), { selected = sections[it].name })
                Spacer(Modifier.height(14.dp))
            }
            when (section) {
                Section.OVERVIEW -> Overview(p)
                Section.CONTROLS -> {
                    TemperatureCards(p, controls, commands)
                    MoveCard(p, controls, commands)
                }
                Section.FILAMENT -> FilamentGroups(p.filament, accent)
                Section.FILES -> extras.files?.let { PrinterFilesList(notReadyReason(p.state), it, extras.printFile) }
                Section.HISTORY -> extras.history?.let { PrintHistoryList(it, extras.onPrintAgain) }
                Section.TIMELAPSES -> extras.timelapses?.let { TimelapseList(it, accent) }
            }
            Spacer(Modifier.height(24.dp))
        }
    }
}

@Composable
private fun Overview(p: PrinterStatus) {
    val studio = LocalStudio.current
    val accent = p.brand.color()
    val shown = p.progress != null && (p.state.active || p.state == PrinterState.FINISHED)
    if (shown) {
        Row(verticalAlignment = Alignment.Bottom) {
            Text("${p.progress}%", Modifier.weight(1f), style = MaterialTheme.typography.displaySmall.merge(NumberStyle).copy(fontSize = 34.sp))
            p.remainingSeconds?.takeIf { p.state.active }?.let {
                Column(horizontalAlignment = Alignment.End) {
                    Text("${formatDuration(it)} left", style = MaterialTheme.typography.titleMedium.merge(NumberStyle))
                    Text("done ${etaClock(it)}", style = MaterialTheme.typography.bodySmall, color = studio.muted)
                }
            }
        }
        Spacer(Modifier.height(8.dp))
        AccentProgress(p.progress ?: 0, if (p.state == PrinterState.PAUSED) studio.warn else accent)
        Spacer(Modifier.height(10.dp))
    }
    p.file?.let { Text(it, style = MaterialTheme.typography.titleSmall, maxLines = 2, overflow = TextOverflow.Ellipsis) }
    p.stage?.let { Text(it, style = MaterialTheme.typography.bodyMedium, color = studio.muted) }
    p.alert?.let { Text(it, style = MaterialTheme.typography.bodyMedium, color = studio.bad) }
    Spacer(Modifier.height(12.dp))
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        TempTile("Nozzle", p.nozzle, Modifier.weight(1f))
        TempTile("Bed", p.bed, Modifier.weight(1f))
        if (p.chamber != null) TempTile("Chamber", p.chamber, Modifier.weight(1f))
    }
    Spacer(Modifier.height(10.dp))
    Panel(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(horizontal = 16.dp, vertical = 6.dp)) {
            if (p.layer != null && p.totalLayers != null) InfoRow("Layer", "${p.layer} / ${p.totalLayers}")
            InfoRow("Model", p.model.ifEmpty { p.brand.label })
            InfoRow("Connection", p.via)
            InfoRow("Serial / ID", p.deviceId)
            InfoRow("Updated", formatAgo(p.updatedAt), last = true)
        }
    }
}

@Composable
private fun TempTile(label: String, t: Temperature?, modifier: Modifier) {
    Panel(modifier) {
        Column(Modifier.padding(14.dp)) {
            Text(label.uppercase(), style = MaterialTheme.typography.labelSmall, color = LocalStudio.current.muted)
            Spacer(Modifier.height(4.dp))
            Text(t?.let { "${it.current.roundToInt()}°" } ?: "–", style = MaterialTheme.typography.titleMedium.merge(NumberStyle), maxLines = 1)
            // The target goes on its own line so a narrow tile never cuts it off.
            Text(
                if (t == null) "" else t.target?.let { "Target ${it.roundToInt()}°" } ?: "Off",
                style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted, maxLines = 1,
            )
        }
    }
}

@Composable
private fun InfoRow(label: String, value: String, last: Boolean = false) {
    Row(Modifier.fillMaxWidth().padding(vertical = 10.dp)) {
        Text(label, Modifier.weight(1f), style = MaterialTheme.typography.bodyMedium, color = LocalStudio.current.muted)
        Spacer(Modifier.width(12.dp))
        Text(value, style = MaterialTheme.typography.bodyMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
    if (!last) HorizontalDivider(color = LocalStudio.current.hairline)
}
