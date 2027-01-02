package app.unifiedslicer.halink

import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus

/** Home Assistant refuses a state longer than this. */
private const val MAX_STATE = 255

/** A file name as it should be read aloud: "part_v2.gcode.3mf" is "part v2". */
fun spokenFile(file: String): String {
    var n = file.substringAfterLast('/')
    while (true) {
        val cut = listOf(".gcode", ".3mf", ".bgcode", ".goo", ".ctb", ".ufp").firstOrNull { n.endsWith(it, true) } ?: break
        n = n.dropLast(cut.length)
    }
    return n.replace('_', ' ').trim().take(60)
}

fun spokenDuration(seconds: Long): String {
    val m = (seconds + 59) / 60
    fun unit(n: Long, name: String) = "$n $name" + if (n == 1L) "" else "s"
    return when {
        m < 60 -> unit(m, "minute")
        m % 60 == 0L -> unit(m / 60, "hour")
        else -> unit(m / 60, "hour") + " " + unit(m % 60, "minute")
    }
}

/** What one printer is doing, without its name: "printing benchy, 42% done, 1 hour 5 minutes left". */
fun describe(p: PrinterStatus): String {
    val file = p.file?.let(::spokenFile)?.takeIf { it.isNotEmpty() }
    val parts = when (p.state) {
        PrinterState.PRINTING, PrinterState.PREPARING, PrinterState.PAUSED -> listOfNotNull(
            when (p.state) {
                PrinterState.PRINTING -> "printing"
                PrinterState.PAUSED -> "paused on"
                else -> "getting ready to print"
            } + " " + (file ?: "a job"),
            p.progress?.let { "$it% done" },
            p.remainingSeconds?.takeIf { p.state != PrinterState.PAUSED }?.let { spokenDuration(it) + " left" },
        )
        PrinterState.FINISHED -> listOf("finished" + (file?.let { " printing $it" } ?: ""))
        PrinterState.FAILED -> listOf("stopped: the last print failed or was cancelled")
        PrinterState.IDLE -> listOf("idle")
        PrinterState.OFFLINE -> listOf("offline")
        PrinterState.UNKNOWN -> listOf("not reporting its status")
    }
    return parts.joinToString(", ").take(MAX_STATE)
}

/** One answer for every printer: the ones with a job, else the ones that finished, else nothing. */
fun summary(printers: List<PrinterStatus>): String {
    if (printers.isEmpty()) return "No printers are connected."
    val told = printers.filter { it.state.active }.ifEmpty { printers.filter { it.state == PrinterState.FINISHED } }
    val silent = printers.filter { it.state == PrinterState.UNKNOWN }
    val sentences = told.map { "${it.name} is ${describe(it)}.".replace(" is finished", " has finished") }
        .ifEmpty { listOf("Nothing is printing.") } +
        (if (silent.isEmpty()) emptyList() else listOf("I can't read ${joinNames(silent.map { it.name })}."))
    return sentences.joinToString(" ").let { if (it.length <= MAX_STATE) it else it.take(MAX_STATE - 1) + "…" }
}

fun joinNames(names: List<String>): String =
    if (names.size < 2) names.joinToString() else names.dropLast(1).joinToString(", ") + " and " + names.last()

/** Decides what to say out loud when printers change. The first look at a printer says nothing. */
class Announcer {
    private val last = HashMap<String, PrinterState>()
    private val alerts = HashMap<String, String?>()
    private val expectedPause = HashMap<String, Long>()

    /** The pause about to happen was asked for, so it isn't news. */
    fun expectPause(id: String, now: Long = System.currentTimeMillis()) { expectedPause[id] = now + 120_000 }

    fun update(printers: List<PrinterStatus>, now: Long = System.currentTimeMillis()): List<String> = printers.mapNotNull { p ->
        // A printer that drops off keeps its last real state, so coming back announces nothing twice.
        if (p.state == PrinterState.OFFLINE || p.state == PrinterState.UNKNOWN) return@mapNotNull null
        val old = last.put(p.deviceId, p.state)
        val newAlert = alerts.put(p.deviceId, p.alert) != p.alert && p.alert != null
        val file = p.file?.let(::spokenFile)?.takeIf { it.isNotEmpty() }
        when {
            old == null -> null
            p.state == PrinterState.FINISHED && old.active -> "${p.name} finished printing" + (file?.let { " $it" } ?: "") + "."
            p.state == PrinterState.FAILED && old.active -> "The print on ${p.name} failed or was stopped."
            p.state == PrinterState.PAUSED && old.active && old != PrinterState.PAUSED ->
                if ((expectedPause.remove(p.deviceId) ?: 0) > now) null else "The print on ${p.name} paused."
            newAlert -> "${p.name} reported a problem. Check the printer."
            else -> null
        }
    }
}
