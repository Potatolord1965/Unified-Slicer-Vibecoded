package app.unifiedslicer.companion.widget

import android.appwidget.AppWidgetManager
import android.content.ComponentName
import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/**
 * Notices when an app update took the widget off the home screen, which some home screens do.
 * An app can't put a widget back by itself, so the Printers tab offers to, in one tap.
 */
class WidgetKeeper(private val context: Context) {
    private val prefs = context.getSharedPreferences("widget", Context.MODE_PRIVATE)
    private val manager = AppWidgetManager.getInstance(context)
    private val provider = ComponentName(context, PrinterWidget::class.java)

    private val _lost = MutableStateFlow(prefs.getBoolean("lost", false))
    /** True when the widget went away around an app update and has not been put back. */
    val lost: StateFlow<Boolean> = _lost.asStateFlow()

    val canPutBack: Boolean get() = manager.isRequestPinAppWidgetSupported

    /** Compares the widgets on the home screen with the last time. */
    @Synchronized
    fun check() {
        val placed = manager.getAppWidgetIds(provider).isNotEmpty()
        val before = prefs.getBoolean("placed", false)
        if (placed) save(placed = true, lost = false)
        else if (before) save(placed = false, lost = justUpdated())
    }

    fun dismiss() = save(placed = false, lost = false)

    /** Asks Android to add the widget; it shows its own question. */
    fun putBack() { manager.requestPinAppWidget(provider, null, null) }

    /** Removing it by hand is the usual reason a widget goes; soon after an update it probably isn't. */
    private fun justUpdated(): Boolean {
        val info = context.packageManager.getPackageInfo(context.packageName, 0)
        return info.lastUpdateTime != info.firstInstallTime && System.currentTimeMillis() - info.lastUpdateTime < UPDATE_WINDOW_MS
    }

    private fun save(placed: Boolean, lost: Boolean) {
        if (prefs.getBoolean("placed", false) != placed || _lost.value != lost) {
            prefs.edit().putBoolean("placed", placed).putBoolean("lost", lost).apply()
        }
        _lost.value = lost
    }

    private companion object {
        const val UPDATE_WINDOW_MS = 60 * 60 * 1000L
    }
}
