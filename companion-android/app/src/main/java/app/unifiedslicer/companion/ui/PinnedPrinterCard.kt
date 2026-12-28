package app.unifiedslicer.companion.ui

import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.PushPin
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.Temperature
import app.unifiedslicer.companion.core.source.Control
import app.unifiedslicer.companion.core.source.PrinterCommand
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.NumberStyle
import app.unifiedslicer.companion.ui.theme.color

/** What a pinned printer's card offers besides its status. */
class PinnedCardActions(
    val controls: Set<Control>,
    /** The camera, or null when the app can't show one for this printer. */
    val camera: (@Composable () -> Unit)?,
    /** Sends a command; returns why it failed, or null. */
    val onCommand: suspend (PrinterCommand) -> String?,
)

/**
 * A pinned printer in the Printers list: a bigger card with its camera, large figures, and
 * Pause or Resume. The pin, or a long press, unpins it.
 */
@OptIn(ExperimentalFoundationApi::class)
@Composable
fun PinnedPrinterCard(p: PrinterStatus, actions: PinnedCardActions, onClick: () -> Unit, onUnpin: () -> Unit) {
    val studio = LocalStudio.current
    val accent = p.brand.color()
    val commands = rememberCommandRunner(p.key, actions.onCommand)
    Column(
        Modifier.fillMaxWidth().clip(RoundedCornerShape(20.dp)).background(studio.panel)
            .combinedClickable(onClick = onClick, onLongClick = onUnpin, onLongClickLabel = "Unpin")
            .padding(12.dp),
    ) {
        actions.camera?.let {
            it()
            Spacer(Modifier.height(8.dp))
        }
        Row(Modifier.padding(start = 4.dp), verticalAlignment = Alignment.CenterVertically) {
            BrandDot(accent, size = 10)
            Spacer(Modifier.width(10.dp))
            Column(Modifier.weight(1f)) {
                Text(p.name, style = MaterialTheme.typography.titleLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text(
                    listOf(p.model.ifEmpty { p.brand.label }, p.via).joinToString(" · "),
                    style = MaterialTheme.typography.bodySmall, color = studio.muted, maxLines = 1, overflow = TextOverflow.Ellipsis,
                )
            }
            Spacer(Modifier.width(8.dp))
            StateBadge(p.state, accent)
            IconButton(onClick = onUnpin) { Icon(Icons.Filled.PushPin, "Unpin", Modifier.size(18.dp), tint = studio.muted) }
        }
        Column(Modifier.padding(horizontal = 4.dp)) {
            p.file?.let {
                Text(it, Modifier.padding(top = 10.dp), style = MaterialTheme.typography.bodyMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
            p.stage?.let { Text(it, Modifier.padding(top = 2.dp), style = MaterialTheme.typography.bodySmall, color = studio.muted) }
            p.alert?.let {
                Text(it, Modifier.padding(top = 4.dp), style = MaterialTheme.typography.bodySmall, color = studio.warn, maxLines = 2, overflow = TextOverflow.Ellipsis)
            }
            if (p.state.active) {
                Spacer(Modifier.height(12.dp))
                AccentProgress(p.progress ?: 0, if (p.state == PrinterState.PAUSED) studio.warn else accent)
                Spacer(Modifier.height(12.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Figure(
                        p.progress?.let { "$it%" } ?: "–",
                        if (p.layer != null && p.totalLayers != null) "Layer ${p.layer}/${p.totalLayers}" else "done",
                        Modifier.weight(1f),
                    )
                    p.remainingSeconds?.takeIf { p.state != PrinterState.PAUSED }?.let {
                        Figure(formatDuration(it), "left", Modifier.weight(1f))
                        Figure(etaClock(it), "finish", Modifier.weight(1f))
                    }
                }
            }
            // While printing the temperatures are on the printer's page, as on the other cards.
            else if (p.nozzle != null || p.bed != null || p.chamber != null) {
                Spacer(Modifier.height(14.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    TempFigure("Nozzle", p.nozzle, Modifier.weight(1f))
                    TempFigure("Bed", p.bed, Modifier.weight(1f))
                    TempFigure("Chamber", p.chamber, Modifier.weight(1f))
                }
            }
            val pause = actions.controls.intersect(setOf(Control.PAUSE, Control.RESUME))
            if (pause.isNotEmpty() && (p.state == PrinterState.PRINTING || p.state == PrinterState.PAUSED)) {
                Spacer(Modifier.height(14.dp))
                ControlRow(p, pause, commands)
            }
            Spacer(Modifier.height(4.dp))
        }
    }
}

@Composable
private fun TempFigure(label: String, t: Temperature?, modifier: Modifier) {
    if (t != null) Figure(formatTemp(t), label, modifier)
}

@Composable
private fun Figure(value: String, label: String, modifier: Modifier) {
    Column(modifier) {
        Text(value, style = MaterialTheme.typography.titleLarge.merge(NumberStyle).copy(fontSize = 20.sp), maxLines = 1, overflow = TextOverflow.Ellipsis)
        Text(label, style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}
