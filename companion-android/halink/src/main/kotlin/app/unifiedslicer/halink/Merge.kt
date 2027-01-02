package app.unifiedslicer.halink

import app.unifiedslicer.companion.core.HubSnapshot
import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.ElegooAccount
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus

private val PrinterStatus.readable get() = state != PrinterState.OFFLINE && state != PrinterState.UNKNOWN

/**
 * One entry per real printer. The same printer can come from a cloud account and from its address
 * on the network; a source that can read it wins, and of those the network one, which also takes
 * commands for printers whose cloud doesn't.
 */
fun mergePrinters(printers: List<PrinterStatus>, lanIds: Set<String>): List<PrinterStatus> =
    printers.groupBy { it.deviceId }.values.map { same ->
        val best = same.sortedWith(compareByDescending<PrinterStatus> { it.readable }.thenByDescending { it.accountId in lanIds }).first()
        // The name given in the maker's app beats one typed at setup.
        best.copy(name = same.firstOrNull { it.accountId !in lanIds }?.name ?: best.name)
    }

/**
 * The Elegoo accounts that aren't needed because every printer on them is read over the network.
 * Elegoo replaces a sign-in each time it is renewed, so a copy kept here would sign the computer
 * it came from out.
 */
fun redundantElegoo(accounts: List<Account>, snap: HubSnapshot): List<Account> {
    val lan = accounts.filterIsInstance<LanPrinter>().map { it.id }.toSet()
    val readOnLan = snap.printers.filter { it.accountId in lan && it.readable }.map { it.deviceId }.toSet()
    return accounts.filterIsInstance<ElegooAccount>().filter { a ->
        val own = snap.printers.filter { it.accountId == a.id }
        a.id !in snap.problems && own.isNotEmpty() && own.all { it.deviceId in readOnLan }
    }
}

/** Shows printers of an account that can't be read as unknown once their last status is too old to trust. */
class Staleness(private val maxAgeMs: Long = 180_000) {
    private val since = HashMap<String, Long>()

    fun apply(snap: HubSnapshot, now: Long = snap.at): List<PrinterStatus> {
        since.keys.retainAll(snap.problems.keys)
        snap.problems.keys.forEach { since.putIfAbsent(it, now) }
        return snap.printers.map { p ->
            if (now - (since[p.accountId] ?: now) < maxAgeMs) p
            else PrinterStatus(p.accountId, p.deviceId, p.name, p.model, p.brand, p.via, PrinterState.UNKNOWN)
        }
    }
}
