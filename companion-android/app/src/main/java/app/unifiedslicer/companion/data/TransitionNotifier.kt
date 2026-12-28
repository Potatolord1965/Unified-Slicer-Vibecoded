package app.unifiedslicer.companion.data

import android.Manifest
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.drawable.Icon
import android.os.Build
import android.os.Bundle
import androidx.core.app.NotificationCompat
import androidx.core.app.NotificationManagerCompat
import androidx.core.content.ContextCompat
import app.unifiedslicer.companion.MainActivity
import app.unifiedslicer.companion.R
import app.unifiedslicer.companion.core.HubSnapshot
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.widget.PrinterWidget

/**
 * Turns each new snapshot into what the user sees outside the app: an alert and a notification
 * when a print finishes, fails, pauses or the printer reports an error, an ongoing progress
 * notification while a print runs, and the home-screen widget. Shared by the live view and the
 * background check, and it remembers each printer's last state, so nothing is announced twice.
 */
class TransitionNotifier(private val context: Context, private val settings: Settings, private val alerts: AlertStore) {
    private val prefs = context.getSharedPreferences("last_states", Context.MODE_PRIVATE)

    init {
        val nm = context.getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(
            NotificationChannel(CHANNEL, "Print status", NotificationManager.IMPORTANCE_DEFAULT).apply {
                description = "A print finished or paused"
            },
        )
        nm.createNotificationChannel(
            NotificationChannel(CHANNEL_PROBLEM, "Print problems", NotificationManager.IMPORTANCE_HIGH).apply {
                description = "A print failed or the printer reported an error"
            },
        )
        nm.createNotificationChannel(
            NotificationChannel(CHANNEL_PROGRESS, "Print progress", NotificationManager.IMPORTANCE_LOW).apply {
                description = "Progress of running prints, updated at each check"
                setShowBadge(false)
            },
        )
    }

    @Synchronized
    fun process(snapshot: HubSnapshot) {
        val edit = prefs.edit()
        for (p in snapshot.printers) {
            val oldAlert = prefs.getString(ALERT_PREFIX + p.key, null)
            val unread = p.state == PrinterState.OFFLINE || p.state == PrinterState.UNKNOWN
            // A printer that can't be read has no alert to report; forgetting the old one would announce it again.
            if (p.alert != oldAlert && !(unread && p.alert == null)) {
                if (p.alert != null) edit.putString(ALERT_PREFIX + p.key, p.alert) else edit.remove(ALERT_PREFIX + p.key)
                // Only a new error is announced; one already showing at the first check is not.
                if (p.alert != null && prefs.contains(STATE_PREFIX + p.key)) announce(p, AlertKind.ERROR, "Printer reported a problem", p.alert)
            }
            val old = prefs.getString(STATE_PREFIX + p.key, null)?.let { runCatching { PrinterState.valueOf(it) }.getOrNull() }
            // A printer that drops off-line keeps its last real state, so coming back does not re-notify.
            if (unread) continue
            edit.putString(STATE_PREFIX + p.key, p.state.name)
            if (old != null && old != p.state) transition(old, p)?.let { (kind, title) -> announce(p, kind, title, null) }
        }
        edit.apply()
        progress(snapshot)
        PrinterWidget.update(context, snapshot, settings.pinned.value)
    }

    private fun transition(old: PrinterState, p: PrinterStatus): Pair<AlertKind, String>? = when (p.state) {
        PrinterState.FINISHED -> if (old.active) AlertKind.FINISHED to "Print finished" else null
        PrinterState.FAILED -> if (old.active) AlertKind.FAILED to "Print failed or was stopped" else null
        PrinterState.PAUSED -> if (old == PrinterState.PRINTING || old == PrinterState.PREPARING) AlertKind.PAUSED to "Print paused" else null
        else -> null
    }

    private fun announce(p: PrinterStatus, kind: AlertKind, title: String, detail: String?) {
        val text = detail ?: listOfNotNull(p.file, p.alert ?: p.stage).joinToString(" · ").ifEmpty { p.via }
        val now = System.currentTimeMillis()
        alerts.add(AppAlert("${p.key}#$now#${kind.name}", p.key, p.name, kind, title, text, now))
        if (!canNotify()) return
        val problem = kind == AlertKind.FAILED || kind == AlertKind.ERROR
        val n = NotificationCompat.Builder(context, if (problem) CHANNEL_PROBLEM else CHANNEL)
            .setSmallIcon(R.drawable.ic_stat_logo)
            .setColor(p.brand.accent.toInt())
            .setContentTitle("${p.name}: $title")
            .setContentText(text)
            .setContentIntent(openPrinter(p))
            .setCategory(if (problem) NotificationCompat.CATEGORY_ERROR else NotificationCompat.CATEGORY_STATUS)
            .setPriority(if (problem) NotificationCompat.PRIORITY_HIGH else NotificationCompat.PRIORITY_DEFAULT)
            .setAutoCancel(true)
            .build()
        NotificationManagerCompat.from(context).notify(p.key.hashCode(), n)
    }

    /**
     * One ongoing notification per print that is running or paused; removed once it ends. Not for
     * a printer that is only heating, homing or starting up, which some printers report while idle.
     */
    private fun progress(snapshot: HubSnapshot) {
        val nm = NotificationManagerCompat.from(context)
        val on = canNotify() && settings.liveProgress.value
        // An account this check couldn't read only has old status: its notifications stay as they
        // are, with their old time, until they time out.
        val wanted = if (on) snapshot.printers.filter { (it.state == PrinterState.PRINTING || it.state == PrinterState.PAUSED) && it.accountId !in snapshot.problems } else emptyList()
        val updated = android.text.format.DateFormat.getTimeFormat(context).format(java.util.Date(snapshot.at))
        wanted.forEach { p -> nm.notify(TAG_PROGRESS, p.key.hashCode(), progressNotification(p, updated)) }
        val shown = prefs.getStringSet(SHOWN_PROGRESS, emptySet()).orEmpty()
        val keep = if (on) shown.filter { key -> snapshot.problems.keys.any { key.startsWith("$it/") } } else emptyList()
        val keys = wanted.map { it.key }.toSet() + keep
        (shown - keys).forEach { nm.cancel(TAG_PROGRESS, it.hashCode()) }
        prefs.edit().putStringSet(SHOWN_PROGRESS, keys).apply()
    }

    /** Removes the progress notifications right away, when they are switched off. */
    @Synchronized
    fun hideProgress() {
        val nm = NotificationManagerCompat.from(context)
        prefs.getStringSet(SHOWN_PROGRESS, emptySet()).orEmpty().forEach { nm.cancel(TAG_PROGRESS, it.hashCode()) }
        prefs.edit().remove(SHOWN_PROGRESS).apply()
    }

    private fun progressNotification(p: PrinterStatus, updated: String): Notification {
        val pct = (p.progress ?: 0).coerceIn(0, 100)
        val title = if (p.state == PrinterState.PAUSED) "${p.name}: paused" else p.name
        val text = listOfNotNull(
            "$pct%",
            p.remainingSeconds?.takeIf { p.state != PrinterState.PAUSED }?.let { formatLeft(it) },
            "Updated $updated",
        ).joinToString(" · ")
        val refresh = PendingIntent.getBroadcast(
            context, 0, Intent(context, RefreshReceiver::class.java),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        if (Build.VERSION.SDK_INT >= 36) {
            // Android 16 Live Update: a progress bar in the brand colour and a status-bar chip.
            val style = Notification.ProgressStyle()
                .setStyledByProgress(true)
                .setProgressSegments(listOf(Notification.ProgressStyle.Segment(100).setColor(p.brand.accent.toInt())))
                .setProgress(pct)
            return Notification.Builder(context, CHANNEL_PROGRESS)
                .setSmallIcon(R.drawable.ic_stat_logo)
                .setContentTitle(title)
                .setContentText(text)
                .setContentIntent(openPrinter(p))
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setTimeoutAfter(STALE_AFTER_MS)
                .setCategory(Notification.CATEGORY_PROGRESS)
                .setStyle(style)
                .setShortCriticalText("$pct%")
                .addAction(Notification.Action.Builder(Icon.createWithResource(context, R.drawable.ic_refresh), "Refresh", refresh).build())
                // Asks Android to promote it to a Live Update (honoured from Android 16 QPR2).
                .addExtras(Bundle().apply { putBoolean("android.requestPromotedOngoing", true) })
                .build()
        }
        return NotificationCompat.Builder(context, CHANNEL_PROGRESS)
            .setSmallIcon(R.drawable.ic_stat_logo)
            .setColor(p.brand.accent.toInt())
            .setContentTitle(title)
            .setContentText(text)
            .setContentIntent(openPrinter(p))
            .setProgress(100, pct, false)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setTimeoutAfter(STALE_AFTER_MS)
            .setCategory(NotificationCompat.CATEGORY_PROGRESS)
            .addAction(R.drawable.ic_refresh, "Refresh", refresh)
            .build()
    }

    private fun formatLeft(seconds: Long): String {
        val m = (seconds + 59) / 60
        return if (m < 60) "${m}m left" else "${m / 60}h ${m % 60}m left"
    }

    private fun openPrinter(p: PrinterStatus): PendingIntent = PendingIntent.getActivity(
        context, p.key.hashCode(),
        Intent(context, MainActivity::class.java).putExtra(MainActivity.EXTRA_PRINTER, p.key)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP),
        PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
    )

    private fun canNotify(): Boolean = settings.notifications.value &&
        (Build.VERSION.SDK_INT < 33 ||
            ContextCompat.checkSelfPermission(context, Manifest.permission.POST_NOTIFICATIONS) == PackageManager.PERMISSION_GRANTED)

    private companion object {
        /**
         * Last state per printer. Renamed from the bare printer key when Bambu cloud printers
         * stopped reading as printing before their first report, so states saved by that bug
         * can't announce one more "finished".
         */
        const val STATE_PREFIX = "state:"
        /**
         * An ongoing notification that no check has renewed for this long goes away on its own,
         * so it can't outlive the print (background checks run every 15 minutes).
         */
        const val STALE_AFTER_MS = 40 * 60 * 1000L
        const val CHANNEL = "print_status"
        const val CHANNEL_PROBLEM = "print_problems"
        const val CHANNEL_PROGRESS = "print_progress"
        const val TAG_PROGRESS = "progress"
        const val SHOWN_PROGRESS = "#progress_shown"
        const val ALERT_PREFIX = "#alert:"
    }
}
