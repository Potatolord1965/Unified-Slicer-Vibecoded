package app.unifiedslicer.companion.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import app.unifiedslicer.companion.core.model.FilamentSlot
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.PrinterFile
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.ui.theme.LocalStudio
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.launch
import java.text.DateFormat
import java.util.Date

/** Spools under this share are flagged as running low. */
private const val LOW_PERCENT = 15

/**
 * Loaded filament, one card per unit (each AMS, AMS HT, Canvas, the external spool). The slot
 * feeding the nozzle has an outline in the brand colour.
 */
@Composable
fun FilamentGroups(slots: List<FilamentSlot>, accent: Color) {
    if (slots.isEmpty()) {
        Text("This printer doesn't report its filament.", style = MaterialTheme.typography.bodyMedium, color = LocalStudio.current.muted)
        return
    }
    val groups = slots.groupBy { it.unit.ifEmpty { "Filament" } }
    groups.forEach { (unit, list) ->
        Panel(Modifier.fillMaxWidth().padding(bottom = 10.dp)) {
            Column(Modifier.padding(12.dp)) {
                Text(unit, style = MaterialTheme.typography.titleSmall)
                Spacer(Modifier.height(10.dp))
                // Four to a row, as on an AMS.
                list.chunked(4).forEach { row ->
                    Row(Modifier.fillMaxWidth().padding(bottom = 6.dp), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        row.forEach { SlotTile(it, accent, Modifier.weight(1f)) }
                        repeat(4 - row.size) { Spacer(Modifier.weight(1f)) }
                    }
                }
            }
        }
    }
}

@Composable
private fun SlotTile(slot: FilamentSlot, accent: Color, modifier: Modifier) {
    val studio = LocalStudio.current
    val shape = RoundedCornerShape(14.dp)
    val fill = slot.color?.let(::parseHex)
    Column(
        modifier.heightIn(min = 76.dp).clip(shape)
            .background(if (slot.empty) Color.Transparent else MaterialTheme.colorScheme.surfaceContainerHigh)
            .border(if (slot.active) 2.dp else 1.dp, if (slot.active) accent else studio.hairline, shape)
            .padding(horizontal = 8.dp, vertical = 8.dp),
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Box(
                Modifier.size(14.dp).clip(CircleShape)
                    .background(if (slot.empty || fill == null) Color.Transparent else fill)
                    .border(1.dp, studio.muted.copy(alpha = 0.5f), CircleShape),
            )
            Spacer(Modifier.width(5.dp))
            Text(slot.label, style = MaterialTheme.typography.labelSmall, color = studio.muted, maxLines = 1)
        }
        Text(
            if (slot.empty) "Empty" else slot.type,
            style = MaterialTheme.typography.labelMedium, maxLines = 1, overflow = TextOverflow.Ellipsis,
            color = if (slot.empty) studio.muted else MaterialTheme.colorScheme.onSurface,
        )
        slot.remainPercent?.takeIf { !slot.empty }?.let { pct ->
            val low = pct < LOW_PERCENT
            Row(verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.weight(1f).height(3.dp).clip(RoundedCornerShape(2.dp)).background(studio.hairline)) {
                    Box(
                        Modifier.fillMaxWidth(pct / 100f).height(3.dp)
                            .background(if (low) studio.warn else if (slot.active) accent else studio.muted),
                    )
                }
                Spacer(Modifier.width(4.dp))
                Text("$pct%", style = MaterialTheme.typography.labelSmall, color = if (low) studio.warn else studio.muted)
            }
        }
    }
}

/** "#RRGGBB" → colour, or null when malformed. */
fun parseHex(hex: String): Color? {
    val v = hex.removePrefix("#").takeIf { it.length == 6 }?.toLongOrNull(16) ?: return null
    return Color(0xFF000000 or v)
}

/** Loads a list when shown (and on Retry), with loading and error states, inside a page. */
@Composable
internal fun <T> LoadList(load: suspend () -> List<T>, empty: String, row: @Composable (T) -> Unit) {
    var attempt by remember { mutableIntStateOf(0) }
    var items by remember { mutableStateOf<List<T>?>(null) }
    var error by remember { mutableStateOf<String?>(null) }
    LaunchedEffect(attempt) {
        error = null
        items = null
        try {
            items = load()
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            error = e.message ?: e.javaClass.simpleName
        }
    }
    val list = items
    when {
        error != null -> Column {
            Text(error.orEmpty(), color = LocalStudio.current.bad, style = MaterialTheme.typography.bodyMedium)
            TextButton(onClick = { attempt++ }) { Text("Retry") }
        }
        list == null -> Box(Modifier.fillMaxWidth().padding(24.dp), contentAlignment = Alignment.Center) { CircularProgressIndicator(Modifier.size(28.dp)) }
        list.isEmpty() -> Text(empty, color = LocalStudio.current.muted, style = MaterialTheme.typography.bodyMedium)
        else -> Panel(Modifier.fillMaxWidth()) {
            Column(Modifier.padding(horizontal = 16.dp)) {
                list.forEachIndexed { i, item ->
                    row(item)
                    if (i < list.lastIndex) HorizontalDivider(color = LocalStudio.current.hairline)
                }
            }
        }
    }
}

/** Why a printer in [state] takes no new print, or null when it takes one. */
fun notReadyReason(state: PrinterState): String? = when {
    state.ready -> null
    state.active -> "The printer is busy with another print."
    state == PrinterState.OFFLINE -> "The printer is offline."
    else -> "The printer's state isn't known yet, so it might be printing."
}

/** Files stored on the printer; tapping one asks before printing it. */
@Composable
fun PrinterFilesList(notReady: String?, load: suspend () -> List<PrinterFile>, onPrint: suspend (PrinterFile) -> String?) {
    var chosen by remember { mutableStateOf<PrinterFile?>(null) }
    var result by remember { mutableStateOf<String?>(null) }
    val scope = rememberCoroutineScope()
    LoadList(load, "No print files on the printer.") { f ->
        Column(Modifier.fillMaxWidth().clickable { chosen = f }.padding(vertical = 12.dp)) {
            Text(f.name, style = MaterialTheme.typography.bodyLarge, maxLines = 2, overflow = TextOverflow.Ellipsis)
            val meta = listOfNotNull(f.sizeBytes?.let(::formatSize), f.modifiedAt?.let(::formatDate))
            if (meta.isNotEmpty()) Text(meta.joinToString(" · "), style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted)
        }
    }
    chosen?.let { f ->
        AlertDialog(
            onDismissRequest = { chosen = null },
            title = { Text("Print this file?") },
            text = { Text(notReady ?: f.name) },
            confirmButton = {
                TextButton(enabled = notReady == null, onClick = {
                    chosen = null
                    scope.launch { result = onPrint(f) ?: "Print started" }
                }) { Text("Print") }
            },
            dismissButton = { TextButton(onClick = { chosen = null }) { Text("Cancel") } },
        )
    }
    result?.let {
        AlertDialog(
            onDismissRequest = { result = null },
            text = { Text(it) },
            confirmButton = { TextButton(onClick = { result = null }) { Text("OK") } },
        )
    }
}

/** Past prints, newest first. */
@Composable
fun PrintHistoryList(load: suspend () -> List<PastPrint>, onPrintAgain: (PastPrint) -> (() -> Unit)?) {
    LoadList(load, "No past prints yet.") { job -> PastPrintRow(job, null, onPrintAgain(job)) }
}

/** [onPrintAgain] is null when the print can't be started again. */
@Composable
fun PastPrintRow(job: PastPrint, printerName: String?, onPrintAgain: (() -> Unit)?) {
    Row(Modifier.fillMaxWidth().padding(vertical = 12.dp), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text(job.name, style = MaterialTheme.typography.bodyLarge, maxLines = 2, overflow = TextOverflow.Ellipsis)
            val meta = listOfNotNull(printerName, job.startedAt?.let(::formatDate), job.durationSeconds?.let(::formatDuration))
            if (meta.isNotEmpty()) Text(meta.joinToString(" · "), style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted)
            if (onPrintAgain != null) TextButton(onClick = onPrintAgain, contentPadding = PaddingValues(end = 12.dp)) { Text("Print again") }
        }
        val label = job.note ?: when (job.state) {
            PrinterState.FINISHED -> "Done"
            PrinterState.FAILED -> "Failed"
            PrinterState.PRINTING -> "Printing"
            else -> ""
        }
        val color = when (job.state) {
            PrinterState.FINISHED -> LocalStudio.current.good
            PrinterState.FAILED -> LocalStudio.current.bad
            else -> LocalStudio.current.muted
        }
        if (label.isNotEmpty()) Text(label, style = MaterialTheme.typography.labelMedium, color = color)
    }
}

fun formatSize(bytes: Long): String = when {
    bytes >= 1L shl 20 -> "%.1f MB".format(bytes / 1048576.0)
    bytes >= 1L shl 10 -> "${bytes shr 10} KB"
    else -> "$bytes B"
}

fun formatDate(at: Long): String = DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT).format(Date(at))
