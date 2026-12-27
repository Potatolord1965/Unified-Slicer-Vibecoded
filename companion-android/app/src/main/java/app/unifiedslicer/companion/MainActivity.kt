package app.unifiedslicer.companion

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import app.unifiedslicer.companion.ui.CompanionNav
import app.unifiedslicer.companion.ui.theme.StudioTheme
import app.unifiedslicer.companion.ui.theme.isDark
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.launch

class MainActivity : ComponentActivity() {
    private val app get() = application as CompanionApp
    private var openPrinter by mutableStateOf<String?>(null)
    private var openSignIn by mutableStateOf<String?>(null)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        openPrinter = intent?.getStringExtra(EXTRA_PRINTER)
        openSignIn = signInCode(intent)
        if (intent?.getBooleanExtra(EXTRA_UPDATE, false) == true) installUpdate()

        if (Build.VERSION.SDK_INT >= 33 && app.settings.notifications.value &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        )
            registerForActivityResult(ActivityResultContracts.RequestPermission()) {}.launch(Manifest.permission.POST_NOTIFICATIONS)

        setContent {
            val mode by app.settings.theme.collectAsStateWithLifecycle()
            val dark = isDark(mode)
            DisposableEffect(dark) {
                val bars = if (dark) SystemBarStyle.dark(android.graphics.Color.TRANSPARENT)
                else SystemBarStyle.light(android.graphics.Color.TRANSPARENT, android.graphics.Color.TRANSPARENT)
                enableEdgeToEdge(statusBarStyle = bars, navigationBarStyle = bars)
                onDispose {}
            }
            StudioTheme(dark) {
                androidx.compose.material3.Surface(color = androidx.compose.material3.MaterialTheme.colorScheme.background) {
                    CompanionNav(app, dark, openPrinter, { openPrinter = null }, openSignIn, { openSignIn = null })
                }
            }
        }

        // Live view: poll while a status screen is visible, drop connections otherwise.
        lifecycleScope.launch {
            repeatOnLifecycle(Lifecycle.State.STARTED) {
                app.inForeground = true
                launch { app.updater.check(maxAgeMs = 6 * 60 * 60 * 1000L) }
                try {
                    app.liveView.collectLatest { live ->
                        if (!live) {
                            app.printers.disconnect()
                            return@collectLatest
                        }
                        while (true) {
                            app.printers.refresh()
                            delay(app.settings.refreshSeconds.value * 1000L)
                        }
                    }
                } finally {
                    app.inForeground = false
                    app.printers.disconnect()
                }
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        intent.getStringExtra(EXTRA_PRINTER)?.let { openPrinter = it }
        signInCode(intent)?.let { openSignIn = it }
        if (intent.getBooleanExtra(EXTRA_UPDATE, false)) installUpdate()
    }

    /** From the "Update ready" notification. */
    private fun installUpdate() {
        lifecycleScope.launch { app.updater.check()?.let { app.updater.install(it) } }
    }

    /** A Unified Slicer sign-in code opened from the camera app (unifiedslicer://signin?…). */
    private fun signInCode(intent: Intent?): String? =
        intent?.data?.takeIf { intent.action == Intent.ACTION_VIEW && it.scheme == "unifiedslicer" && it.host == "signin" }?.toString()

    companion object {
        const val EXTRA_PRINTER = "printer"
        const val EXTRA_UPDATE = "update"
    }
}
