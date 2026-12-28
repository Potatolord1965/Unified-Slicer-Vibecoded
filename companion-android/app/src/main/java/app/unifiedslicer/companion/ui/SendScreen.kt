package app.unifiedslicer.companion.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import app.unifiedslicer.companion.core.HubSnapshot
import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.SlicedFor
import app.unifiedslicer.companion.core.model.SlicedMatch
import app.unifiedslicer.companion.core.source.PrintJob
import app.unifiedslicer.companion.core.source.printBlockedReason
import app.unifiedslicer.companion.core.source.printableBy
import app.unifiedslicer.companion.data.SendState
import app.unifiedslicer.companion.ui.add.FormScaffold
import app.unifiedslicer.companion.ui.add.Hint
import app.unifiedslicer.companion.ui.add.PrimaryButton
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.color
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

private fun sizeText(bytes: Long) = if (bytes >= 1 shl 20) "%.1f MB".format(bytes / 1048576.0) else "${(bytes + 1023) / 1024} KB"

/**
 * Pick a printer for a printer-ready file, then watch the upload and start. Sliced files only run
 * on the printer they were made for, so a file sliced for another brand can't be sent, and one
 * that doesn't say (or names a model the app can't place) asks first.
 */
@Composable
fun SendScreen(
    job: PrintJob?,
    accounts: List<Account>,
    snapshot: HubSnapshot?,
    send: SendState?,
    onSend: (PrinterStatus, PrintJob) -> Unit,
    onCancel: () -> Unit,
    onClose: () -> Unit,
) {
    // Kept outside the send, so that trying again after a failure doesn't forget the picked printer.
    var selected by rememberSaveable(job?.file?.path) { mutableStateOf<String?>(null) }
    FormScaffold("Send to printer", onClose) {
        if (send != null) {
            SendProgress(send, onCancel, onClose)
            return@FormScaffold
        }
        if (job == null) {
            Hint("No file selected.")
            return@FormScaffold
        }
        val slicedFor by produceState<String?>(null, job) { value = withContext(Dispatchers.IO) { SlicedFor.read(job.file) } }
        val studio = LocalStudio.current
        Panel(Modifier.fillMaxWidth()) {
            Column(Modifier.padding(16.dp)) {
                Text(job.name, style = MaterialTheme.typography.titleMedium, maxLines = 2, overflow = TextOverflow.Ellipsis)
                Text(sizeText(job.file.length()), style = MaterialTheme.typography.bodySmall, color = studio.muted)
                Text(
                    slicedFor?.let { "Sliced for $it" } ?: "The file doesn't say which printer it was sliced for",
                    style = MaterialTheme.typography.bodySmall, color = studio.muted,
                )
            }
        }
        val byId = accounts.associateBy { it.id }
        val printers = snapshot?.printers.orEmpty()
        val able = printers.filter { p -> byId[p.accountId]?.let { printableBy(it, job.name) } == true }
        val match = able.associate { it.key to SlicedFor.match(slicedFor, it.brand, it.model) }
        val ready = able.filter { it.state.ready && match[it.key] != SlicedMatch.MISMATCH }
        val choice = if (selected == null) ready.singleOrNull() else ready.firstOrNull { it.key == selected }
        var confirm by remember { mutableStateOf<PrinterStatus?>(null) }

        if (able.isEmpty()) {
            Hint("None of your printers can take this file. The phone cannot slice, so the file has to be sliced for the printer.")
        } else {
            SectionLabel("Printer")
            able.forEach { p ->
                val enabled = p in ready
                val reason = when {
                    match[p.key] == SlicedMatch.MISMATCH -> "Sliced for a different printer"
                    else -> notReadyReason(p.state)
                }
                Panel(Modifier.fillMaxWidth(), onClick = if (enabled) ({ selected = p.key }) else null) {
                    Row(Modifier.padding(start = 4.dp, end = 14.dp, top = 6.dp, bottom = 6.dp), verticalAlignment = Alignment.CenterVertically) {
                        RadioButton(selected = choice?.key == p.key, onClick = if (enabled) ({ selected = p.key }) else null, enabled = enabled)
                        Column(Modifier.weight(1f)) {
                            Row(verticalAlignment = Alignment.CenterVertically) {
                                BrandDot(p.brand.color())
                                Spacer(Modifier.width(8.dp))
                                Text(p.name, style = MaterialTheme.typography.bodyLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            }
                            Text(
                                reason ?: p.via,
                                style = MaterialTheme.typography.bodySmall,
                                color = if (reason == null && enabled) studio.good else studio.muted,
                            )
                        }
                        Spacer(Modifier.width(8.dp))
                        StateBadge(p.state, p.brand.color())
                    }
                }
                Spacer(Modifier.height(8.dp))
            }
        }
        // Brands that take no prints from this app: say why once.
        accounts.filter { a -> printers.any { it.accountId == a.id } }.mapNotNull { printBlockedReason(it) }.distinct().forEach { Hint(it) }

        if (choice != null) Hint("The print starts right away. Make sure the bed is clear and the right filament is loaded.")
        PrimaryButton(
            if (choice != null) "Send and print on ${choice.name}" else "Send and print",
            busy = false,
            enabled = choice != null,
        ) {
            choice?.let { p -> if (match[p.key] == SlicedMatch.MATCH) onSend(p, job) else confirm = p }
        }
        Spacer(Modifier.height(16.dp))

        confirm?.let { p ->
            AlertDialog(
                onDismissRequest = { confirm = null },
                title = { Text("Is this the right printer?") },
                text = {
                    Text(
                        slicedFor?.let { "The file was sliced for $it. Only print it on ${p.name} if that is the same printer." }
                            ?: "The file doesn't say which printer it was sliced for. Only print it on ${p.name} if it was sliced for that printer.",
                    )
                },
                confirmButton = { TextButton(onClick = { confirm = null; onSend(p, job) }) { Text("Print") } },
                dismissButton = { TextButton(onClick = { confirm = null }) { Text("Cancel") } },
            )
        }
    }
}

@Composable
private fun SendProgress(send: SendState, onCancel: () -> Unit, onClose: () -> Unit) {
    val studio = LocalStudio.current
    Panel(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            Text(send.file, style = MaterialTheme.typography.titleMedium, maxLines = 2, overflow = TextOverflow.Ellipsis)
            Text("to ${send.printer}", style = MaterialTheme.typography.bodySmall, color = studio.muted)
            Spacer(Modifier.height(16.dp))
            AccentProgress(send.percent, if (send.error != null) studio.bad else if (send.done) studio.good else MaterialTheme.colorScheme.primary)
            Spacer(Modifier.height(10.dp))
            Text(
                send.error ?: send.status,
                style = MaterialTheme.typography.bodyMedium,
                color = if (send.error != null) studio.bad else MaterialTheme.colorScheme.onSurface,
            )
        }
    }
    if (send.running) {
        OutlinedButton(onClick = onCancel, modifier = Modifier.fillMaxWidth()) { Text("Cancel") }
        Hint("You can leave this screen; the send keeps going while the app is open.")
    } else {
        PrimaryButton(if (send.error != null) "Try again" else "Done", busy = false, onClick = onClose)
    }
}
