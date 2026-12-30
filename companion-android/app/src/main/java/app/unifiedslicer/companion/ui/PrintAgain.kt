package app.unifiedslicer.companion.ui

import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.net.Uri
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilterChip
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.BambuAccount
import app.unifiedslicer.companion.core.model.FilamentSlot
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.Reprint
import app.unifiedslicer.companion.core.model.ReprintChoice
import app.unifiedslicer.companion.ui.theme.LocalStudio
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.launch

private const val BAMBU_HANDY = "bbl.intl.bambulab.com"

/** Whether the history offers Print again for [job]: from here, or in Bambu Handy for a Bambu account. */
fun canPrintAgain(account: Account?, job: PastPrint): Boolean =
    if (account is BambuAccount) !job.state.active else job.file != null

/**
 * Asks before starting a past print again. [prepare] checks that the printer is free and still has
 * the file; [start] starts it and returns why it failed, or null.
 */
@Composable
fun PrintAgainDialog(
    entry: JobEntry,
    prepare: suspend () -> Reprint,
    start: suspend (Reprint, ReprintChoice) -> String?,
    onClose: () -> Unit,
) {
    var print by remember(entry) { mutableStateOf<Reprint?>(null) }
    var slots by remember(entry) { mutableStateOf<Map<Int, FilamentSlot>>(emptyMap()) }
    var smoothPlate by remember(entry) { mutableStateOf(false) }
    var starting by remember(entry) { mutableStateOf(false) }
    // How it ended: an error, or that the print started.
    var result by remember(entry) { mutableStateOf<String?>(null) }
    val scope = rememberCoroutineScope()
    LaunchedEffect(entry) {
        try {
            print = prepare().also { slots = it.suggestedSlots() }
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            result = e.message ?: e.javaClass.simpleName
        }
    }
    val ready = print
    val studio = LocalStudio.current
    AlertDialog(
        onDismissRequest = { if (!starting) onClose() },
        title = { Text(if (result == null) "Print again?" else entry.printer.name) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                val done = result
                when {
                    done != null -> Text(done)
                    ready == null -> Waiting("Checking ${entry.printer.name}…")
                    starting -> Waiting("Starting the print…")
                    else -> {
                        Text("${entry.job.name} on ${entry.printer.name}")
                        ready.filaments.forEach { f ->
                            val chosen = slots[f.tool]
                            Column {
                                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                    f.color?.let(::parseHex)?.let { BrandDot(it) }
                                    Text("Filament ${f.tool + 1}: ${f.type.ifEmpty { "unknown" }}", style = MaterialTheme.typography.titleSmall)
                                }
                                Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                    ready.slots.forEach { s ->
                                        FilterChip(
                                            selected = chosen == s,
                                            enabled = !s.empty,
                                            onClick = { slots = slots + (f.tool to s) },
                                            label = { Text("${s.label} · ${if (s.empty) "Empty" else s.type}") },
                                            leadingIcon = s.color?.takeIf { !s.empty }?.let(::parseHex)?.let { c -> { BrandDot(c) } },
                                        )
                                    }
                                }
                                val warning = when {
                                    chosen == null -> "Choose a Canvas slot"
                                    !Reprint.sameMaterial(f.type, chosen.type) -> "Slot ${chosen.label} holds ${chosen.type}, not what the file was sliced for."
                                    else -> null
                                }
                                if (warning != null) Text(warning, style = MaterialTheme.typography.bodySmall, color = studio.warn)
                            }
                        }
                        if (ready.choosePlate) Column {
                            Text("Build plate side", style = MaterialTheme.typography.titleSmall)
                            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                FilterChip(selected = !smoothPlate, onClick = { smoothPlate = false }, label = { Text("Textured") })
                                FilterChip(selected = smoothPlate, onClick = { smoothPlate = true }, label = { Text("Smooth") })
                            }
                        }
                        Text(
                            "The print starts right away. Make sure the bed is clear and the right filament is loaded.",
                            style = MaterialTheme.typography.bodySmall, color = studio.muted,
                        )
                    }
                }
            }
        },
        confirmButton = {
            if (result != null) TextButton(onClick = onClose) { Text("OK") }
            else TextButton(
                enabled = ready != null && !starting && ready.filaments.all { it.tool in slots },
                onClick = {
                    if (ready != null && !starting) {
                        starting = true
                        scope.launch { result = start(ready, ReprintChoice(slots, smoothPlate)) ?: "Print started" }
                    }
                },
            ) { Text("Print") }
        },
        dismissButton = { if (result == null && !starting) TextButton(onClick = onClose) { Text("Cancel") } },
    )
}

@Composable
private fun Waiting(text: String) {
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        CircularProgressIndicator(Modifier.size(22.dp), strokeWidth = 2.dp)
        Text(text)
    }
}

/** Bambu Lab printers refuse prints started by other apps, so this one opens Bambu's. */
@Composable
fun BambuHandyDialog(job: PastPrint, onClose: () -> Unit) {
    val context = LocalContext.current
    AlertDialog(
        onDismissRequest = onClose,
        title = { Text("Print again in Bambu Handy") },
        text = {
            Text(
                "Bambu Lab printers only start prints from Bambu's own apps. In Bambu Handy, open Printing History, " +
                    "pick “${job.name}” and tap Print Again. It keeps cloud prints from the last 3 months.",
            )
        },
        confirmButton = { TextButton(onClick = { openBambuHandy(context); onClose() }) { Text("Open Bambu Handy") } },
        dismissButton = { TextButton(onClick = onClose) { Text("Cancel") } },
    )
}

/** Opens Bambu Handy, or its store page when it isn't installed. */
private fun openBambuHandy(context: Context) {
    val app = context.packageManager.getLaunchIntentForPackage(BAMBU_HANDY)
    try {
        context.startActivity(app ?: Intent(Intent.ACTION_VIEW, Uri.parse("https://play.google.com/store/apps/details?id=$BAMBU_HANDY")))
    } catch (_: ActivityNotFoundException) {
        // No browser or store either: nothing to open.
    }
}
