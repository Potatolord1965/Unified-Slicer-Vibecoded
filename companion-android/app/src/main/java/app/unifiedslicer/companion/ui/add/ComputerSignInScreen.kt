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
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.unit.dp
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
 * [expired]: the ids of the [saved] accounts whose sign-in no longer works.
 */
@Composable
fun ComputerSignInScreen(
    codeText: String,
    askFirst: Boolean,
    http: OkHttpClient,
    saved: List<Account>,
    expired: Set<String>,
    onBack: () -> Unit,
    onScanAgain: () -> Unit,
    onImport: (List<Account>) -> Unit,
) {
    var result by remember { mutableStateOf<HandedOver?>(null) }
    var error by remember { mutableStateOf<String?>(null) }
    var confirmed by remember(codeText) { mutableStateOf(!askFirst) }
    val code = remember(codeText) { SignInCode.parse(codeText) }
    LaunchedEffect(codeText, confirmed) {
        if (code == null) {
            error = "That isn't a Unified Slicer sync code. On the computer, open Accounts and click Sync accounts."
            return@LaunchedEffect
        }
        if (!confirmed) return@LaunchedEffect
        try {
            result = SignInHandoff(http).fetch(code)
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            error = e.message ?: "Couldn't sync with the computer."
        }
    }

    FormScaffold("Sync accounts", onBack) {
        val r = result
        when {
            error != null -> {
                ErrorText(error)
                OutlinedButton(onClick = onScanAgain, modifier = Modifier.fillMaxWidth()) { Text("Scan again") }
            }
            code != null && !confirmed -> {
                Hint(
                    "Sync accounts with Unified Slicer on the computer at ${code.hosts.joinToString(" or ")}? " +
                        "Only continue if you just made a sync code on your own computer.",
                )
                PrimaryButton("Continue", busy = false) { confirmed = true }
                OutlinedButton(onClick = onBack, modifier = Modifier.fillMaxWidth()) { Text("Cancel") }
            }
            code == null || r == null -> Row(verticalAlignment = Alignment.CenterVertically) {
                CircularProgressIndicator(Modifier.size(20.dp), strokeWidth = 2.dp)
                Spacer(Modifier.width(12.dp))
                Hint("Getting your accounts from the computer…")
            }
            else -> SyncChoices(code, r, http, saved, expired, onScanAgain, onImport)
        }
    }
}

/** The accounts each side would get, each with a checkbox, and the button that syncs the ticked ones. */
@Composable
private fun ColumnScope.SyncChoices(
    code: SignInCode,
    r: HandedOver,
    http: OkHttpClient,
    saved: List<Account>,
    expired: Set<String>,
    onScanAgain: () -> Unit,
    onImport: (List<Account>) -> Unit,
) {
    // Taken once: the lists must not change under the person's ticks when a refresh ends.
    val missing = remember(r) { accountsToSend(saved, r.accounts, expired) }
    val toSend = if (r.takesAccounts) missing else emptyList()
    val here = remember(r) { r.accounts.map { a -> saved.firstOrNull { it.sameLogin(a) } } }
    // New accounts start ticked. One this phone has keeps its own sign-in, unless that stopped working.
    var get by remember(r) {
        mutableStateOf(r.accounts.indices.filter { i -> here[i].let { it == null || it.id in expired } }.toSet())
    }
    var send by remember(r) { mutableStateOf(toSend.indices.toSet()) }
    var busy by remember(r) { mutableStateOf(false) }
    var sendError by remember(r) { mutableStateOf<String?>(null) }
    val scope = rememberCoroutineScope()

    if (r.accounts.isEmpty() && toSend.isEmpty()) {
        Hint("Neither ${r.computer} nor this phone is signed in to a printer service yet.")
    } else {
        Hint("Sign-ins go straight between this phone and ${r.computer}, encrypted.")
    }
    if (r.accounts.isNotEmpty()) {
        AccountChoices("Add to this phone", r.accounts, get, { i ->
            val mine = here[i]
            when {
                mine == null -> "New"
                mine.id in expired -> "Signs in again"
                else -> "Already here"
            }
        }) { get = it }
    }
    if (toSend.isNotEmpty()) AccountChoices("Add to ${r.computer}", toSend, send, { "New" }) { send = it }
    if (!r.takesAccounts && missing.isNotEmpty()) {
        Hint("To send this phone's accounts to the computer too, update Unified Slicer there.")
    }
    ErrorText(sendError)
    PrimaryButton(if (get.isEmpty() && send.isEmpty()) "Done" else "Sync accounts", busy = busy) {
        busy = true
        sendError = null
        scope.launch {
            try {
                if (r.takesAccounts) SignInHandoff(http).send(code, toSend.filterIndexed { i, _ -> i in send })
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                // With nothing to send, the computer only misses the word that the phone is done.
                if (send.isNotEmpty()) {
                    sendError = e.message ?: "Couldn't send the accounts to the computer."
                    busy = false
                    return@launch
                }
            }
            onImport(r.accounts.filterIndexed { i, _ -> i in get })
        }
    }
    OutlinedButton(onClick = onScanAgain, enabled = !busy, modifier = Modifier.fillMaxWidth()) { Text("Scan again") }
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
