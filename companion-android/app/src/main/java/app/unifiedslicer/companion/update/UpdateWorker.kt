package app.unifiedslicer.companion.update

import android.Manifest
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import androidx.core.app.NotificationCompat
import androidx.core.app.NotificationManagerCompat
import androidx.core.content.ContextCompat
import androidx.work.Constraints
import androidx.work.CoroutineWorker
import androidx.work.ExistingPeriodicWorkPolicy
import androidx.work.NetworkType
import androidx.work.PeriodicWorkRequestBuilder
import androidx.work.WorkManager
import androidx.work.WorkerParameters
import app.unifiedslicer.companion.CompanionApp
import app.unifiedslicer.companion.MainActivity
import app.unifiedslicer.companion.R
import java.util.concurrent.TimeUnit

/** Twice a day on Wi-Fi: downloads a new build and posts "Update ready", one tap to install. */
class UpdateWorker(context: Context, params: WorkerParameters) : CoroutineWorker(context, params) {
    override suspend fun doWork(): Result {
        val app = applicationContext as CompanionApp
        val updater = app.updater
        val info = updater.check(maxAgeMs = TimeUnit.HOURS.toMillis(6)) ?: return Result.success()
        if (!updater.download(info)) return Result.success()
        notifyReady(app, info)
        return Result.success()
    }

    private fun notifyReady(context: Context, info: UpdateInfo) {
        if (Build.VERSION.SDK_INT >= 33 &&
            ContextCompat.checkSelfPermission(context, Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) return
        val prefs = context.getSharedPreferences("updates", Context.MODE_PRIVATE)
        if (prefs.getLong("notified", 0) == info.versionCode) return
        val nm = context.getSystemService(NotificationManager::class.java)
        if (Build.VERSION.SDK_INT >= 26) nm.createNotificationChannel(NotificationChannel(CHANNEL, "App updates", NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(
            context, 7,
            Intent(context, MainActivity::class.java).putExtra(MainActivity.EXTRA_UPDATE, true).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val n = NotificationCompat.Builder(context, CHANNEL)
            .setSmallIcon(R.drawable.ic_stat_logo)
            .setContentTitle("Unified Monitor ${info.versionName} is ready")
            .setContentText("Tap to install the update")
            .setContentIntent(open)
            .setAutoCancel(true)
            .build()
        NotificationManagerCompat.from(context).notify("update", 1, n)
        prefs.edit().putLong("notified", info.versionCode).apply()
    }

    companion object {
        private const val CHANNEL = "app_updates"

        fun schedule(context: Context) {
            val request = PeriodicWorkRequestBuilder<UpdateWorker>(12, TimeUnit.HOURS)
                .setConstraints(Constraints.Builder().setRequiredNetworkType(NetworkType.UNMETERED).build())
                .build()
            WorkManager.getInstance(context).enqueueUniquePeriodicWork("app-update", ExistingPeriodicWorkPolicy.KEEP, request)
        }
    }
}
