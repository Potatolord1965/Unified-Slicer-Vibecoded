package app.unifiedslicer.companion

import android.app.Application
import kotlinx.coroutines.flow.MutableStateFlow
import app.unifiedslicer.companion.core.net.defaultHttpClient
import app.unifiedslicer.companion.data.AccountStore
import app.unifiedslicer.companion.data.AlertStore
import app.unifiedslicer.companion.data.PrinterRepository
import app.unifiedslicer.companion.data.Settings
import app.unifiedslicer.companion.data.StatusWorker
import app.unifiedslicer.companion.data.TransitionNotifier
import app.unifiedslicer.companion.update.UpdateWorker
import app.unifiedslicer.companion.update.Updater

class CompanionApp : Application() {
    val http by lazy { defaultHttpClient() }
    lateinit var accounts: AccountStore private set
    lateinit var settings: Settings private set
    lateinit var alerts: AlertStore private set
    lateinit var notifier: TransitionNotifier private set
    lateinit var printers: PrinterRepository private set
    lateinit var updater: Updater private set

    /** True while an activity is visible; the background check then leaves the work to the live view. */
    @Volatile var inForeground = false

    /**
     * True while a screen that shows live printer status is open (Printers, a printer, Alerts).
     * Only then does the open app keep printers connected and refresh them on a timer.
     */
    val liveView = MutableStateFlow(true)

    override fun onCreate() {
        super.onCreate()
        accounts = AccountStore(this)
        settings = Settings(this)
        alerts = AlertStore(this)
        notifier = TransitionNotifier(this, settings, alerts)
        printers = PrinterRepository(http, accounts, notifier) { inForeground }
        StatusWorker.schedule(this, settings.backgroundChecks.value)
        updater = Updater(this, http)
        if (updater.enabled) UpdateWorker.schedule(this)
    }
}
