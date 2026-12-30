package app.unifiedslicer.companion.data

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.os.Build
import androidx.work.CoroutineWorker
import androidx.work.Data
import androidx.work.ExistingWorkPolicy
import androidx.work.OneTimeWorkRequestBuilder
import androidx.work.OutOfQuotaPolicy
import androidx.work.WorkManager
import androidx.work.WorkerParameters
import app.unifiedslicer.companion.CompanionApp
import app.unifiedslicer.companion.core.source.PrinterCommand

/** Pause and Resume on the progress notification (and Samsung's Now Bar card, which shows it). */
class PrintActionReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val key = intent.getStringExtra(KEY) ?: return
        val pause = intent.action == PAUSE
        (context.applicationContext as CompanionApp).notifier.note(key, if (pause) "Pausing…" else "Resuming…")
        PrintActionWorker.start(context, key, pause)
    }

    companion object {
        private const val KEY = "printer"
        private const val PAUSE = "app.unifiedslicer.companion.PAUSE"
        private const val RESUME = "app.unifiedslicer.companion.RESUME"

        fun intent(context: Context, key: String, pause: Boolean): PendingIntent = PendingIntent.getBroadcast(
            context, key.hashCode(),
            Intent(context, PrintActionReceiver::class.java).setAction(if (pause) PAUSE else RESUME).putExtra(KEY, key),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
    }
}

/** Sends the command: connecting to a printer's cloud can outlast what a receiver is allowed. */
class PrintActionWorker(context: Context, params: WorkerParameters) : CoroutineWorker(context, params) {
    override suspend fun doWork(): Result {
        val app = applicationContext as CompanionApp
        val key = inputData.getString(KEY) ?: return Result.failure()
        val pause = inputData.getBoolean(PAUSE, true)
        // Held back by Android for too long: the user may have changed their mind since.
        val error = if (System.currentTimeMillis() - inputData.getLong(AT, 0) > MAX_WAIT_MS) "it took too long to start"
        else app.printers.controlFromNotification(key, if (pause) PrinterCommand.Pause else PrinterCommand.Resume)
        if (error != null) app.notifier.note(key, "Couldn't ${if (pause) "pause" else "resume"}: $error")
        return Result.success()
    }

    companion object {
        private const val KEY = "printer"
        private const val PAUSE = "pause"
        private const val AT = "at"
        private const val MAX_WAIT_MS = 2 * 60 * 1000L

        fun start(context: Context, key: String, pause: Boolean) {
            val request = OneTimeWorkRequestBuilder<PrintActionWorker>()
                .setInputData(Data.Builder().putString(KEY, key).putBoolean(PAUSE, pause).putLong(AT, System.currentTimeMillis()).build())
                // Before Android 12 expedited work needs its own notification.
                .apply { if (Build.VERSION.SDK_INT >= 31) setExpedited(OutOfQuotaPolicy.RUN_AS_NON_EXPEDITED_WORK_REQUEST) }
                .build()
            // A second tap while the first is still being sent does nothing.
            WorkManager.getInstance(context).enqueueUniqueWork("print-action:$key", ExistingWorkPolicy.KEEP, request)
        }
    }
}
