package app.unifiedslicer.companion.ui.add

import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.TextButton
import androidx.compose.material3.Checkbox
import androidx.compose.ui.semantics.Role
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.unit.dp
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import androidx.lifecycle.viewmodel.compose.viewModel
import app.unifiedslicer.companion.core.handoff.HandedOver
import app.unifiedslicer.companion.core.handoff.SignInCode
import app.unifiedslicer.companion.core.handoff.SignInHandoff
import app.unifiedslicer.companion.core.handoff.accountsToSend
import app.unifiedslicer.companion.core.handoff.sameLogin
import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.ui.Panel
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.color
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.launch
import okhttp3.OkHttpClient

/**
 * Syncs accounts with Unified Slicer on a computer (Accounts > Sync accounts): this phone gets the
 * computer's and sends its own back. [codeText] is the scanned QR code. Nothing is saved or sent
 * until the person confirms the lists.
 *
 * [askFirst]: the code came in as a link, which any web page or app can open, so nothing is
 * fetched until the person taps Continue. A code scanned in this app is fetched straight away.
 * [endedSignIns] asks the services for the ids of the [saved] accounts whose sign-in no longer works.
 * [onImport] saves the accounts; the screen stays open until [onDone].
 */
@Composable
fun ComputerSignInScreen(
    codeText: String,
    askFirst: Boolean,
    http: OkHttpClient,
    saved: List<Account>,
    endedSignIns: suspend () -> Set<String>,
    onBack: () -> Unit,
    onScanAgain: () -> Unit,
    onImport: (List<Account>) -> Unit,
    onDone: () -> Unit,
) {
    val sync = viewModel(key = codeText) { AccountSync(codeText, askFirst, http, endedSignIns) }
    val code = sync.code
    // Here, not in AccountSync: after a rotation these are the new screen's.
    LaunchedEffect(sync.received) {
        sync.received?.let(onImport)
        sync.received = null
    }
    LaunchedEffect(sync.done, sync.received) { if (sync.done && sync.received == null) onDone() }

    FormScaffold("Sync accounts", onBack) {
        val r = sync.result
        when {
            sync.error != null -> {
                ErrorText(sync.error)
                OutlinedButton(onClick = onScanAgain, modifier = Modifier.fillMaxWidth()) { Text("Scan again") }
            }
            code != null && !sync.confirmed -> {
                Hint(
                    "Sync accounts with Unified Slicer on the computer at ${code.hosts.joinToString(" or ")}? " +
                        "Only continue if you just made a sync code on your own computer.",
                )
                PrimaryButton("Continue", busy = false) { sync.fetch() }
                OutlinedButton(onClick = onBack, modifier = Modifier.fillMaxWidth()) { Text("Cancel") }
            }
            code == null || r == null -> Row(verticalAlignment = Alignment.CenterVertically) {
                CircularProgressIndicator(Modifier.size(20.dp), strokeWidth = 2.dp)
                Spacer(Modifier.width(12.dp))
                Hint("Getting your accounts from the computer…")
            }
            else -> SyncChoices(sync, r, saved, onScanAgain)
        }
    }
}

/** The accounts each side would get, each with a checkbox, and the button that syncs the ticked ones. */
@Composable
private fun ColumnScope.SyncChoices(sync: AccountSync, r: HandedOver, saved: List<Account>, onScanAgain: () -> Unit) {
    val c = sync.choices ?: Choices(r, saved, sync.ended).also { sync.choices = it }

    if (r.accounts.isEmpty() && c.toSend.isEmpty()) {
        Hint("Neither ${r.computer} nor this phone is signed in to a printer service yet.")
    } else {
        Hint("Sign-ins go straight between this phone and ${r.computer}, encrypted.")
    }
    if (c.imported) {
        if (c.get.isNotEmpty()) Hint("The accounts from ${r.computer} are on this phone now.")
    } else if (r.accounts.isNotEmpty()) {
        AccountChoices("Add to this phone", r.accounts, c.get, { c.notes[it] }) { c.get = it }
    }
    if (c.toSend.isNotEmpty()) AccountChoices("Add to ${r.computer}", c.toSend, c.send, { "New" }) { c.send = it }
    if (c.computerTooOld) {
        Hint("To send this phone's accounts to the computer too, update Unified Slicer there.")
    }
    ErrorText(sync.sendError)
    val nothing = (c.imported || c.get.isEmpty()) && c.send.isEmpty()
    PrimaryButton(if (nothing) "Done" else "Sync accounts", busy = sync.busy) { sync.sync(r, c) }
    OutlinedButton(onClick = onScanAgain, enabled = !sync.busy, modifier = Modifier.fillMaxWidth()) { Text("Scan again") }
}

/**
 * One scanned code. The computer hands its accounts over only once, so they are kept here, where a
 * rotation doesn't lose them. In memory only: sign-ins don't go into the saved state of the screen.
 */
private class AccountSync(codeText: String, askFirst: Boolean, http: OkHttpClient, private val endedSignIns: suspend () -> Set<String>) : ViewModel() {
    val code = SignInCode.parse(codeText)
    private val handoff = SignInHandoff(http)
    var confirmed by mutableStateOf(false)
        private set
    var result by mutableStateOf<HandedOver?>(null)
        private set
    var error by mutableStateOf<String?>(null)
        private set
    /** The ids of this phone's accounts whose sign-in no longer works; set before [result]. */
    var ended = emptySet<String>()
        private set
    var choices: Choices? = null
    var busy by mutableStateOf(false)
        private set
    var sendError by mutableStateOf<String?>(null)
        private set

    /** The computer's accounts the person ticked, until the screen has saved them. */
    var received by mutableStateOf<List<Account>?>(null)
    var done by mutableStateOf(false)
        private set

    init {
        if (code == null) {
            error = "That isn't a Unified Slicer sync code. On the computer, open Accounts and click Sync accounts."
        } else if (!askFirst) {
            fetch()
        }
    }

    fun fetch() {
        if (confirmed || code == null) return
        confirmed = true
        viewModelScope.launch {
            try {
                val offer = handoff.fetch(code)
                // Asked now, not taken from the last status check: signing in on the computer ends this
                // phone's Elegoo sign-in, and the phone would keep that one over the computer's.
                ended = endedSignIns()
                result = offer
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                error = e.message ?: "Couldn't sync with the computer."
            }
        }
    }

    fun sync(r: HandedOver, c: Choices) {
        if (busy || code == null) return
        busy = true
        sendError = null
        // First, and once: these are here already, whether or not the computer still answers.
        if (!c.imported) {
            received = r.accounts.filterIndexed { i, _ -> i in c.get }
            c.imported = true
        }
        viewModelScope.launch {
            try {
                if (r.takesAccounts) handoff.send(code, r, c.toSend.filterIndexed { i, _ -> i in c.send })
                done = true
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                // With nothing to send, the computer only misses the word that the phone is done.
                if (c.send.isEmpty()) done = true else sendError = e.message ?: "Couldn't send the accounts to the computer."
            }
            busy = false
        }
    }
}

/** What the person ticks. Made once: the lists must not change under the ticks when a refresh ends. */
private class Choices(r: HandedOver, saved: List<Account>, expired: Set<String>) {
    private val missing = accountsToSend(saved, r.accounts, expired)
    private val here = r.accounts.map { a -> saved.firstOrNull { it.sameLogin(a) } }
    val toSend = if (r.takesAccounts) missing else emptyList()
    val computerTooOld = !r.takesAccounts && missing.isNotEmpty()
    val notes = here.map { if (it == null) "New" else if (it.id in expired) "Signs in again" else "Already here" }

    // New accounts start ticked. One this phone has keeps its own sign-in, unless that stopped working.
    var get by mutableStateOf(here.indices.filter { i -> here[i].let { it == null || it.id in expired } }.toSet())
    var send by mutableStateOf(toSend.indices.toSet())
    var imported by mutableStateOf(false)
}

@Composable
private fun AccountChoices(title: String, accounts: List<Account>, on: Set<Int>, note: (Int) -> String, onChange: (Set<Int>) -> Unit) {
    val all = accounts.indices.toSet()
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text(title, Modifier.weight(1f), style = MaterialTheme.typography.titleSmall)
        TextButton(onClick = { onChange(if (on == all) emptySet() else all) }) { Text(if (on == all) "Clear all" else "Select all") }
    }
    Panel(Modifier.fillMaxWidth()) {
        Column {
            accounts.forEachIndexed { i, a ->
                Row(
                    Modifier.fillMaxWidth().toggleable(i in on, role = Role.Checkbox) { onChange(if (it) on + i else on - i) }
                        .padding(horizontal = 8.dp, vertical = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Checkbox(checked = i in on, onCheckedChange = null)
                    Spacer(Modifier.width(8.dp))
                    Box(Modifier.size(10.dp).clip(CircleShape).background(a.brand.color()))
                    Spacer(Modifier.width(12.dp))
                    Column(Modifier.weight(1f)) {
                        Text(a.kindLabel, style = MaterialTheme.typography.bodyLarge)
                        Text(a.label, style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted)
                    }
                    Text(
                        note(i),
                        style = MaterialTheme.typography.labelSmall,
                        color = LocalStudio.current.muted,
                        modifier = Modifier.padding(end = 8.dp),
                    )
                }
                if (i < accounts.lastIndex) HorizontalDivider(color = LocalStudio.current.hairline)
            }
        }
    }
}
