package app.unifiedslicer.companion.data

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent

/** "Refresh" on the progress notification and the widget: checks the printers now. */
class RefreshReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) = StatusWorker.checkNow(context)
}
