package app.unifiedslicer.companion.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.pulltorefresh.PullToRefreshBox
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.ui.theme.LocalStudio
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope

/** A past print with the printer it ran on. */
data class JobEntry(val printer: PrinterStatus, val job: PastPrint)

/**
 * Every printer's prints in one list: what is printing now, then past prints newest first, from
 * the printers whose service keeps a history this app can read.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun JobsScreen(
    /** The printers are not known yet. */
    connecting: Boolean,
    printers: List<PrinterStatus>,
    /** Printers with a readable history. */
    withHistory: List<PrinterStatus>,
    load: suspend (PrinterStatus) -> List<PastPrint>,
    onOpen: (String) -> Unit,
    /** What Print again does for a past print; null when it can't be started again. */
    onPrintAgain: (PrinterStatus, PastPrint) -> (() -> Unit)?,
) {
    var attempt by remember { mutableIntStateOf(0) }
    var loading by remember { mutableStateOf(false) }
    var entries by remember { mutableStateOf<List<JobEntry>?>(null) }
    var failed by remember { mutableStateOf<List<String>>(emptyList()) }
    val keys = withHistory.map { it.key }
    LaunchedEffect(attempt, keys, connecting) {
        loading = true
        if (connecting) return@LaunchedEffect
        val results = coroutineScope {
            withHistory.map { p ->
                async {
                    try {
                        p to load(p)
                    } catch (e: CancellationException) {
                        throw e
                    } catch (e: Exception) {
                        p to null
                    }
                }
            }.awaitAll()
        }
        failed = results.filter { it.second == null }.map { it.first.name }
        entries = results.flatMap { (p, list) -> list.orEmpty().map { JobEntry(p, it) } }
            .sortedByDescending { it.job.startedAt ?: 0L }
        loading = false
    }
    val muted = LocalStudio.current.muted
    val active = homeOrder(printers, emptyList()).filter { it.state.active }
    Column(Modifier.fillMaxSize()) {
        Text("Jobs", Modifier.padding(start = 20.dp, top = 16.dp, bottom = 4.dp), style = MaterialTheme.typography.headlineMedium)
        PullToRefreshBox(isRefreshing = loading && (entries != null || attempt > 0), onRefresh = { attempt++ }, modifier = Modifier.fillMaxSize()) {
            LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(start = 20.dp, end = 20.dp, bottom = 24.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                if (active.isNotEmpty()) {
                    item { SectionLabel("Printing now") }
                    items(active, key = { "now-" + it.key }) { p -> PrinterCard(p, pinned = false, onClick = { onOpen(p.key) }, onLongClick = {}) }
                }
                item { SectionLabel("History") }
                val list = entries
                when {
                    !connecting && withHistory.isEmpty() -> item {
                        Text("None of your printers keeps a history this app can read. Bambu Lab and Elegoo accounts, the Centauri Carbon 2 and Klipper printers do.",
                            style = MaterialTheme.typography.bodyMedium, color = muted)
                    }
                    list == null -> item {
                        Box(Modifier.fillMaxWidth().padding(24.dp), contentAlignment = Alignment.Center) { CircularProgressIndicator(Modifier.size(28.dp)) }
                    }
                    list.isEmpty() && failed.size >= withHistory.size -> {} // the line below says so
                    list.isEmpty() -> item { Text("No past prints yet.", style = MaterialTheme.typography.bodyMedium, color = muted) }
                    else -> item {
                        Panel(Modifier.fillMaxWidth()) {
                            Column(Modifier.padding(horizontal = 16.dp)) {
                                list.forEachIndexed { i, e ->
                                    PastPrintRow(e.job, e.printer.name, onPrintAgain(e.printer, e.job))
                                    if (i < list.lastIndex) HorizontalDivider(color = LocalStudio.current.hairline)
                                }
                            }
                        }
                    }
                }
                if (failed.isNotEmpty()) item {
                    Text("Couldn't load the history of ${failed.joinToString()}. Pull down to try again.",
                        style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.warn)
                }
            }
        }
    }
}
