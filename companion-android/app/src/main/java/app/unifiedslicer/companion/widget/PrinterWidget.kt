package app.unifiedslicer.companion.widget

import android.app.PendingIntent
import android.appwidget.AppWidgetManager
import android.appwidget.AppWidgetProvider
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.text.format.DateUtils
import android.view.View
import android.widget.RemoteViews
import app.unifiedslicer.companion.CompanionApp
import app.unifiedslicer.companion.MainActivity
import app.unifiedslicer.companion.R
import app.unifiedslicer.companion.core.HubSnapshot
import app.unifiedslicer.companion.core.ShownPrinter
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.nextShown
import app.unifiedslicer.companion.data.RefreshReceiver
import app.unifiedslicer.companion.data.StatusWorker
import app.unifiedslicer.companion.ui.homeOrder

/**
 * Home-screen widget: one printer's progress, when it was last checked, and a refresh button.
 * It shows the first pinned printer, else the print that finishes soonest. It is redrawn after
 * every check, so it is as fresh as the background checks (every 15 minutes) or the open app.
 *
 * Android throws away what a widget shows when its app is updated and asks for it again, in a new
 * process that has not checked any printer yet. So the last printer shown is saved and drawn
 * until that check is done. (Renaming this class would remove the widgets people have placed.)
 */
class PrinterWidget : AppWidgetProvider() {
    override fun onUpdate(context: Context, manager: AppWidgetManager, ids: IntArray) {
        val app = context.applicationContext as CompanionApp
        val snapshot = app.printers.snapshot.value
        update(context, snapshot, app.settings.pinned.value)
        if (snapshot == null) StatusWorker.checkNow(context)
    }

    override fun onDeleted(context: Context, ids: IntArray) = (context.applicationContext as CompanionApp).widgets.check()

    companion object {
        fun update(context: Context, snapshot: HubSnapshot?, pinned: List<String>) {
            val prefs = context.getSharedPreferences("widget", Context.MODE_PRIVATE)
            val last = ShownPrinter.fromJson(prefs.getString("shown", null))
            val shown = if (snapshot == null) last else nextShown(last, snapshot, homeOrder(snapshot.printers, pinned).firstOrNull(), pinned)
            if (shown != last) prefs.edit().putString("shown", shown?.toJson()).apply()

            (context.applicationContext as CompanionApp).widgets.check()
            val manager = AppWidgetManager.getInstance(context)
            val ids = manager.getAppWidgetIds(ComponentName(context, PrinterWidget::class.java))
            if (ids.isEmpty()) return
            val v = RemoteViews(context.packageName, R.layout.widget_printer)
            val p = shown?.printer
            if (p == null) {
                v.setTextViewText(R.id.widget_name, context.getString(R.string.app_name))
                v.setTextViewText(R.id.widget_status, if (snapshot == null) "Checking…" else "No printers yet")
                v.setViewVisibility(R.id.widget_progress, View.GONE)
                v.setTextViewText(R.id.widget_left, "")
            } else {
                show(v, p)
            }
            v.setTextViewText(R.id.widget_updated, (shown?.at ?: snapshot?.at)?.let { "Updated " + formatTime(context, it) }.orEmpty())
            val open = Intent(context, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
            p?.let { open.putExtra(MainActivity.EXTRA_PRINTER, it.key) }
            v.setOnClickPendingIntent(
                R.id.widget_root,
                PendingIntent.getActivity(context, 1, open, PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE),
            )
            v.setOnClickPendingIntent(
                R.id.widget_refresh,
                PendingIntent.getBroadcast(context, 1, Intent(context, RefreshReceiver::class.java), PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE),
            )
            manager.updateAppWidget(ids, v)
        }

        /** The time, with the date when it wasn't today. */
        private fun formatTime(context: Context, at: Long): String {
            val date = if (DateUtils.isToday(at)) 0 else DateUtils.FORMAT_SHOW_DATE or DateUtils.FORMAT_ABBREV_MONTH
            return DateUtils.formatDateTime(context, at, DateUtils.FORMAT_SHOW_TIME or date)
        }

        private fun show(v: RemoteViews, p: PrinterStatus) {
            v.setTextViewText(R.id.widget_name, p.name)
            val pct = p.progress?.coerceIn(0, 100)
            val status = when {
                p.state.active && pct != null -> "${p.state.label} · $pct%"
                else -> p.state.label
            }
            v.setTextViewText(R.id.widget_status, status)
            val color = when (p.state) {
                PrinterState.PAUSED -> 0xFFF5B83D.toInt()
                PrinterState.FAILED -> 0xFFE5484D.toInt()
                PrinterState.FINISHED -> 0xFF3DD68C.toInt()
                PrinterState.PRINTING, PrinterState.PREPARING -> p.brand.accent.toInt()
                else -> 0xFFA1A1A8.toInt()
            }
            v.setTextColor(R.id.widget_status, color)
            if (p.state.active) {
                v.setViewVisibility(R.id.widget_progress, View.VISIBLE)
                v.setProgressBar(R.id.widget_progress, 100, pct ?: 0, pct == null)
            } else {
                v.setViewVisibility(R.id.widget_progress, View.GONE)
            }
            val left = p.remainingSeconds?.takeIf { p.state == PrinterState.PRINTING }?.let {
                val m = (it + 59) / 60
                if (m < 60) "${m}m left" else "${m / 60}h ${m % 60}m left"
            } ?: p.file.orEmpty()
            v.setTextViewText(R.id.widget_left, left)
        }
    }
}
