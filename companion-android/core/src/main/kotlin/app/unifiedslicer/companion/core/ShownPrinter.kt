package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.net.LenientJson
import kotlinx.serialization.Serializable

/** The printer the home-screen widget shows, as of [at]; saved so it outlives the app's process. */
@Serializable
data class ShownPrinter(val printer: PrinterStatus, val at: Long) {
    fun toJson(): String = LenientJson.encodeToString(serializer(), this)

    companion object {
        /** Null for text that can't be read, such as one saved by a version with other states. */
        fun fromJson(text: String?): ShownPrinter? =
            text?.let { runCatching { LenientJson.decodeFromString(serializer(), it) }.getOrNull() }
    }
}

/**
 * What the widget shows after a check. [first] is the printer to show from [snapshot]. When this check
 * couldn't read the [last] one's account, that one stays, with its old time: right after a restart
 * the snapshot has no earlier status to fall back on. A pinned printer still replaces an unpinned
 * one, and after [HOLD_MS] any printer that can be read does.
 */
fun nextShown(last: ShownPrinter?, snapshot: HubSnapshot, first: PrinterStatus?, pinned: List<String>): ShownPrinter? {
    // The hub repeats the last known status of an account it couldn't read.
    val next = first?.let { ShownPrinter(it, if (it.accountId in snapshot.problems) it.updatedAt else snapshot.at) }
    val old = last?.printer ?: return next
    if (old.accountId !in snapshot.problems) return next
    if (first == null || first.key == old.key) return last
    val missing = snapshot.printers.none { it.key == old.key }
    val outranked = first.key in pinned && old.key !in pinned
    return if (missing && !outranked && snapshot.at - last.at < HOLD_MS) last else next
}

private const val HOLD_MS = 40 * 60 * 1000L
