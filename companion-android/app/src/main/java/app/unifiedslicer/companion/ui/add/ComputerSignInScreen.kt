package app.unifiedslicer.companion.ui.add

import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.TextButton
import androidx.compose.material3.Checkbox
import androidx.compose.ui.semantics.Role
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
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
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.unit.dp
import app.unifiedslicer.companion.core.handoff.HandedOver
import app.unifiedslicer.companion.core.handoff.SignInCode
import app.unifiedslicer.companion.core.handoff.SignInHandoff
import app.unifiedslicer.companion.core.handoff.sameLogin
import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.ui.Panel
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.color
import okhttp3.OkHttpClient

/**
 * Signs in with the accounts Unified Slicer on a computer hands over (Accounts > Sign in on phone).
 * [codeText] is the scanned QR code. Nothing is saved until the person confirms the list.
 *
 * [askFirst]: the code came in as a link, which any web page or app can open, so nothing is
 * fetched until the person taps Continue. A code scanned in this app is fetched straight away.
 */
@Composable
fun ComputerSignInScreen(
    codeText: String,
    askFirst: Boolean,
    http: OkHttpClient,
    saved: List<Account>,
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
            error = "That isn't a Unified Slicer sign-in code. On the computer, open Accounts and click Sign in on phone."
            return@LaunchedEffect
        }
        if (!confirmed) return@LaunchedEffect
        try {
            result = SignInHandoff(http).fetch(code)
        } catch (e: Exception) {
            error = e.message ?: "Couldn't sign in from the computer."
        }
    }

    FormScaffold("Sign in from computer", onBack) {
        val r = result
        when {
            error != null -> {
                ErrorText(error)
                OutlinedButton(onClick = onScanAgain, modifier = Modifier.fillMaxWidth()) { Text("Scan again") }
            }
            code != null && !confirmed -> {
                Hint(
                    "Get your sign-ins from Unified Slicer on the computer at ${code.hosts.joinToString(" or ")}? " +
                        "Only continue if you just made a sign-in code on your own computer.",
                )
                PrimaryButton("Continue", busy = false) { confirmed = true }
                OutlinedButton(onClick = onBack, modifier = Modifier.fillMaxWidth()) { Text("Cancel") }
            }
            r == null -> Row(verticalAlignment = Alignment.CenterVertically) {
                CircularProgressIndicator(Modifier.size(20.dp), strokeWidth = 2.dp)
                Spacer(Modifier.width(12.dp))
                Hint("Getting your sign-ins from the computer…")
            }
            r.accounts.isEmpty() -> {
                Hint("${r.computer} isn't signed in to any printer service this app supports.")
                OutlinedButton(onClick = onBack, modifier = Modifier.fillMaxWidth()) { Text("Close") }
            }
            else -> {
                Hint("From ${r.computer}. They're stored encrypted on this phone only.")
                // Every account starts ticked; untick the ones to leave off this phone.
                var off by remember(r) { mutableStateOf(emptySet<Int>()) }
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                    Text("Choose which accounts to add", Modifier.weight(1f), style = MaterialTheme.typography.titleSmall)
                    TextButton(onClick = { off = if (off.isEmpty()) r.accounts.indices.toSet() else emptySet() }) {
                        Text(if (off.isEmpty()) "Clear all" else "Select all")
                    }
                }
                Panel(Modifier.fillMaxWidth()) {
                    Column {
                        r.accounts.forEachIndexed { i, a ->
                            val replaces = saved.any { it.sameLogin(a) }
                            val on = i !in off
                            Row(
                                Modifier.fillMaxWidth().toggleable(on, role = Role.Checkbox) { off = if (it) off - i else off + i }
                                    .padding(horizontal = 8.dp, vertical = 6.dp),
                                verticalAlignment = Alignment.CenterVertically,
                            ) {
                                Checkbox(checked = on, onCheckedChange = null)
                                Spacer(Modifier.width(8.dp))
                                Box(Modifier.size(10.dp).clip(CircleShape).background(a.brand.color()))
                                Spacer(Modifier.width(12.dp))
                                Column(Modifier.weight(1f)) {
                                    Text(a.kindLabel, style = MaterialTheme.typography.bodyLarge)
                                    Text(a.label, style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted)
                                }
                                Text(
                                    if (replaces) "Replaces saved" else "New",
                                    style = MaterialTheme.typography.labelSmall,
                                    color = LocalStudio.current.muted,
                                    modifier = Modifier.padding(end = 8.dp),
                                )
                            }
                            if (i < r.accounts.lastIndex) HorizontalDivider(color = LocalStudio.current.hairline)
                        }
                    }
                }
                val picked = r.accounts.filterIndexed { i, _ -> i !in off }
                val n = picked.size
                PrimaryButton(
                    when (n) {
                        0 -> "Choose at least one account"
                        1 -> "Sign in to 1 account"
                        else -> "Sign in to $n accounts"
                    },
                    busy = false,
                    enabled = n > 0,
                ) { onImport(picked) }
                OutlinedButton(onClick = onScanAgain, modifier = Modifier.fillMaxWidth()) { Text("Scan again") }
            }
        }
    }
}
