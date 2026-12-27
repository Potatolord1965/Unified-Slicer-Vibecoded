package app.unifiedslicer.companion.ui

import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus

private fun rank(s: PrinterState) = when (s) {
    PrinterState.PRINTING, PrinterState.PREPARING -> 0
    PrinterState.PAUSED -> 1
    PrinterState.FAILED -> 2
    PrinterState.FINISHED -> 3
    PrinterState.IDLE -> 4
    PrinterState.UNKNOWN -> 5
    PrinterState.OFFLINE -> 6
}

/**
 * The order of the Printers tab and the widget: pinned printers first, in the order they were
 * pinned, then running prints by which finishes soonest, then paused, failed, finished, idle and
 * offline printers.
 */
fun homeOrder(printers: List<PrinterStatus>, pinned: List<String>): List<PrinterStatus> {
    val pins = pinned.mapNotNull { k -> printers.firstOrNull { it.key == k } }
    val rest = printers.filter { it.key !in pinned }.sortedWith(
        compareBy<PrinterStatus>(
            { rank(it.state) },
            { if (rank(it.state) == 0) it.remainingSeconds ?: Long.MAX_VALUE else 0L },
            { it.name.lowercase() },
        ),
    )
    return pins + rest
}
