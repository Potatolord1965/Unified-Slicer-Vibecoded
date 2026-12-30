package app.unifiedslicer.companion

import android.app.Application
import kotlinx.coroutines.flow.MutableStateFlow
import app.unifiedslicer.companion.core.net.defaultHttpClient
import app.unifiedslicer.companion.core.source.controlsFor
import app.unifiedslicer.companion.core.search.ModelSearch
import app.unifiedslicer.companion.core.search.searchModels
import app.unifiedslicer.companion.data.AccountStore
import app.unifiedslicer.companion.data.AlertStore
import app.unifiedslicer.companion.data.PrinterRepository
import app.unifiedslicer.companion.data.Settings
import app.unifiedslicer.companion.data.StatusWorker
import app.unifiedslicer.companion.data.TransitionNotifier
import app.unifiedslicer.companion.update.UpdateWorker
import app.unifiedslicer.companion.update.Updater
import app.unifiedslicer.companion.widget.WidgetKeeper
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.launch
import java.util.concurrent.TimeUnit

class CompanionApp : Application() {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    val http by lazy { defaultHttpClient() }
    /** Model search on Discover. One slow site must not hold up the others for long, so each gets 10 seconds. */
    val search by lazy {
        val client = http.newBuilder().callTimeout(10, TimeUnit.SECONDS).build()
        ModelSearch(scope) { site, query, page -> client.searchModels(site, query, page) }
    }
    lateinit var accounts: AccountStore private set
    lateinit var settings: Settings private set
    lateinit var alerts: AlertStore private set
    lateinit var notifier: TransitionNotifier private set
    lateinit var printers: PrinterRepository private set
    lateinit var updater: Updater private set
    lateinit var widgets: WidgetKeeper private set

    /** True while an activity is visible; the background check then leaves the work to the live view. */
    @Volatile var inForeground = false

    /**
     * True while a screen that shows live printer status is open (Printers, a printer, Alerts).
     * Only then does the open app keep printers connected and refresh them on a timer.
     */
    val liveView = MutableStateFlow(true)

    override fun onCreate() {
        super.onCreate()
        widgets = WidgetKeeper(this)
        accounts = AccountStore(this)
        settings = Settings(this)
        alerts = AlertStore(this)
        notifier = TransitionNotifier(this, settings, alerts) { id ->
            accounts.accounts.value.firstOrNull { it.id == id }?.let(::controlsFor).orEmpty()
        }
        printers = PrinterRepository(http, accounts, notifier, { inForeground }, { inForeground && liveView.value })
        StatusWorker.schedule(this, settings.backgroundChecks.value)
        updater = Updater(this, http)
        if (updater.enabled) UpdateWorker.schedule(this)
        scope.launch {
            combine(settings.notifications, settings.liveProgress) { all, progress -> all && progress }
                .collect { on -> if (!on) notifier.hideProgress() }
        }
    }
}
