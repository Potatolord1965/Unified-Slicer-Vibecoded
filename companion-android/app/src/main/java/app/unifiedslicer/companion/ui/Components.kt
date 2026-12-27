package app.unifiedslicer.companion.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.border
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.PushPin
import androidx.compose.material.icons.outlined.WarningAmber
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.NumberStyle
import app.unifiedslicer.companion.ui.theme.color

@Composable
fun stateColor(state: PrinterState, accent: Color): Color {
    val s = LocalStudio.current
    return when (state) {
        PrinterState.PRINTING, PrinterState.FINISHED -> s.good
        PrinterState.PREPARING -> accent
        PrinterState.PAUSED -> s.warn
        PrinterState.FAILED -> s.bad
        PrinterState.IDLE -> MaterialTheme.colorScheme.onSurface.copy(alpha = 0.75f)
        PrinterState.OFFLINE, PrinterState.UNKNOWN -> s.muted
    }
}

/** A small pill with a coloured dot and the state's name. */
@Composable
fun StateBadge(state: PrinterState, accent: Color, modifier: Modifier = Modifier) {
    val c = stateColor(state, accent)
    Row(
        modifier
            .clip(RoundedCornerShape(50))
            .background(LocalStudio.current.panel)
            .border(1.dp, LocalStudio.current.hairline, RoundedCornerShape(50))
            .padding(horizontal = 10.dp, vertical = 5.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Box(Modifier.size(7.dp).clip(CircleShape).background(c))
        Spacer(Modifier.width(6.dp))
        Text(state.label, style = MaterialTheme.typography.labelMedium)
    }
}

/** A rounded card on the panel colour. */
@Composable
fun Panel(modifier: Modifier = Modifier, onClick: (() -> Unit)? = null, content: @Composable () -> Unit) {
    val shape = RoundedCornerShape(20.dp)
    Box(
        modifier
            .clip(shape)
            .background(LocalStudio.current.panel)
            .let { if (onClick != null) it.clickable(onClick = onClick) else it },
    ) { content() }
}

@Composable
fun AccentProgress(progress: Int, accent: Color, modifier: Modifier = Modifier) {
    LinearProgressIndicator(
        progress = { progress.coerceIn(0, 100) / 100f },
        modifier = modifier.fillMaxWidth().height(6.dp).clip(RoundedCornerShape(3.dp)),
        color = accent,
        trackColor = LocalStudio.current.hairline,
        drawStopIndicator = {},
    )
}

@Composable
fun BrandDot(color: Color, size: Int = 8) = Box(Modifier.size(size.dp).clip(CircleShape).background(color))

/** One printer in the Printers list. A long press pins or unpins it. */
@OptIn(ExperimentalFoundationApi::class)
@Composable
fun PrinterCard(p: PrinterStatus, pinned: Boolean, onClick: () -> Unit, onLongClick: () -> Unit) {
    val accent = p.brand.color()
    val muted = LocalStudio.current.muted
    val shape = RoundedCornerShape(20.dp)
    Box(
        Modifier.fillMaxWidth().clip(shape).background(LocalStudio.current.panel)
            .combinedClickable(onClick = onClick, onLongClick = onLongClick, onLongClickLabel = if (pinned) "Unpin" else "Pin to top"),
    ) {
        Column(Modifier.padding(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                BrandDot(accent)
                Spacer(Modifier.width(8.dp))
                Column(Modifier.weight(1f)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text(p.name, style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis,
                            modifier = Modifier.weight(1f, fill = false))
                        if (pinned) {
                            Spacer(Modifier.width(6.dp))
                            Icon(Icons.Filled.PushPin, "Pinned", Modifier.size(14.dp), tint = muted)
                        }
                    }
                    Text(
                        listOf(p.model.ifEmpty { p.brand.label }, p.via).joinToString(" · "),
                        style = MaterialTheme.typography.bodySmall, color = muted, maxLines = 1, overflow = TextOverflow.Ellipsis,
                    )
                }
                Spacer(Modifier.width(8.dp))
                StateBadge(p.state, accent)
            }
            if (p.state.active) {
                Spacer(Modifier.height(12.dp))
                Row(verticalAlignment = Alignment.Bottom) {
                    Text(p.file ?: p.stage ?: "", Modifier.weight(1f), style = MaterialTheme.typography.bodyMedium,
                        maxLines = 1, overflow = TextOverflow.Ellipsis)
                    p.progress?.let { Text("$it%", style = MaterialTheme.typography.titleMedium.merge(NumberStyle)) }
                }
                Spacer(Modifier.height(8.dp))
                AccentProgress(p.progress ?: 0, if (p.state == PrinterState.PAUSED) LocalStudio.current.warn else accent)
                Spacer(Modifier.height(8.dp))
                val meta = listOfNotNull(
                    p.remainingSeconds?.takeIf { p.state != PrinterState.PAUSED }?.let { "${formatDuration(it)} left · done ${etaClock(it)}" },
                    if (p.layer != null && p.totalLayers != null) "Layer ${p.layer}/${p.totalLayers}" else null,
                )
                if (meta.isNotEmpty()) Text(meta.joinToString(" · "), style = MaterialTheme.typography.bodySmall, color = muted, maxLines = 1)
            } else {
                Spacer(Modifier.height(8.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(14.dp), verticalAlignment = Alignment.CenterVertically) {
                    if (p.nozzle != null) Text("Nozzle ${formatTemp(p.nozzle)}", style = MaterialTheme.typography.bodySmall, color = muted)
                    if (p.bed != null) Text("Bed ${formatTemp(p.bed)}", style = MaterialTheme.typography.bodySmall, color = muted)
                    p.alert?.let {
                        Icon(Icons.Outlined.WarningAmber, null, Modifier.size(14.dp), tint = LocalStudio.current.warn)
                        Text(it, style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.warn, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                }
            }
        }
    }
}

@Composable
fun SectionLabel(text: String, modifier: Modifier = Modifier) {
    Text(
        text.uppercase(),
        modifier.padding(top = 20.dp, bottom = 8.dp),
        style = MaterialTheme.typography.labelSmall,
        color = LocalStudio.current.muted,
    )
}

/** Segmented pills, e.g. Overview · Controls · Filament. Scrolls sideways when there are many. */
@Composable
fun PillTabs(labels: List<String>, selected: Int, onSelect: (Int) -> Unit, modifier: Modifier = Modifier) {
    val studio = LocalStudio.current
    // Up to four tabs share the bar evenly; more scroll sideways.
    val fill = labels.size <= 4
    Row(
        modifier.fillMaxWidth().clip(RoundedCornerShape(50)).background(studio.panel).padding(3.dp)
            .let { if (fill) it else it.horizontalScroll(rememberScrollState()) },
    ) {
        labels.forEachIndexed { i, label ->
            val on = i == selected
            Box(
                Modifier.let { if (fill) it.weight(1f) else it }.heightIn(min = 38.dp).clip(RoundedCornerShape(50))
                    .background(if (on) MaterialTheme.colorScheme.surfaceContainerHighest else Color.Transparent)
                    .clickable(role = Role.Tab) { onSelect(i) }
                    .padding(horizontal = if (fill) 4.dp else 16.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    label,
                    style = MaterialTheme.typography.labelLarge,
                    color = if (on) MaterialTheme.colorScheme.onSurface else studio.muted,
                    maxLines = 1,
                )
            }
        }
    }
}
