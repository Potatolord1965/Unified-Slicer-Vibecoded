package app.unifiedslicer.companion.data

import android.content.Context
import app.unifiedslicer.companion.core.HubSnapshot
import app.unifiedslicer.companion.core.PrinterHub
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.camera.CameraFeed
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.PrinterFile
import app.unifiedslicer.companion.core.model.Reprint
import app.unifiedslicer.companion.core.model.ReprintChoice
import app.unifiedslicer.companion.core.model.Timelapse
import app.unifiedslicer.companion.core.source.LateCommand
import app.unifiedslicer.companion.core.source.PrintJob
import app.unifiedslicer.companion.core.source.PrinterCommand
import app.unifiedslicer.companion.core.source.lateCommand
import kotlinx.coroutines.async
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import okhttp3.OkHttpClient
import java.io.File
import java.io.IOException
import java.util.concurrent.atomic.AtomicInteger

/**
 * Live printer status for the UI. The activity drives [refresh] on a timer while it is visible, and
 * the background check uses [checkInBackground], so each account only ever has one client.
 */
class PrinterRepository(
    val http: OkHttpClient,
    private val store: AccountStore,
    private val notifier: TransitionNotifier,
    /** True while a screen is open: connections are only kept open then. */
    private val inForeground: () -> Boolean,
    /** True while a screen with live printer status is open; see CompanionApp.liveView. */
    private val isLive: () -> Boolean,
) {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private val hub = PrinterHub(SourceContext(http, { store.update(it) }, AgoraRtm))
    private val running = Mutex()

    private val _snapshot = MutableStateFlow<HubSnapshot?>(null)
    val snapshot: StateFlow<HubSnapshot?> = _snapshot.asStateFlow()

    private val _refreshing = MutableStateFlow(false)
    val refreshing: StateFlow<Boolean> = _refreshing.asStateFlow()

    init {
        scope.launch {
            var ids: List<String>? = null
            store.accounts.collect { accounts ->
                hub.setAccounts(accounts)
                val changed = accounts.map { it.id } != ids
                ids = accounts.map { it.id }
                // Started by the background check, the app has no screen to connect for; the
                // activity refreshes as soon as one opens. An added or removed account has to
                // show, so that waits for a running refresh; a renewed sign-in does not.
                if (inForeground()) { if (changed) running.withLock { refreshLocked() } else refresh() }
            }
        }
    }

    /** Refreshes every account; a call while one is running is dropped. */
    suspend fun refresh() {
        if (!running.tryLock()) return
        try {
            refreshLocked()
        } finally {
            running.unlock()
        }
    }

    private suspend fun refreshLocked() {
        try {
            _refreshing.value = true
            val snap = hub.refresh()
            _snapshot.value = snap
            notifier.process(snap)
        } finally {
            _refreshing.value = false
        }
    }

    /**
     * One check while the app is closed. Uses the live view's hub rather than a second one: two
     * clients renewing one Elegoo session at once would sign it out. The connections are dropped
     * again afterwards, unless a screen opened meanwhile.
     */
    suspend fun checkInBackground(timeoutMs: Long) {
        hub.setAccounts(store.accounts.value)
        try {
            running.withLock {
                val snap = hub.refresh(timeoutMs)
                _snapshot.value = snap
                notifier.process(snap)
            }
        } finally {
            // Also when the check was cancelled: nothing else would close them.
            withContext(NonCancellable) { if (!inForeground()) dropConnections() }
        }
    }

    private val _pendingFile = MutableStateFlow<PrintJob?>(null)
    /** A printer-ready file waiting for the user to pick a printer. */
    val pendingFile: StateFlow<PrintJob?> = _pendingFile.asStateFlow()

    private val _send = MutableStateFlow<SendState?>(null)
    /** The send in progress or just finished; null when there is none. */
    val send: StateFlow<SendState?> = _send.asStateFlow()
    private var sendJob: Job? = null

    fun offerFile(job: PrintJob?) {
        _pendingFile.value = job
        if (job != null && _send.value?.running != true) _send.value = null
    }

    /** Sends in the app's scope, so leaving the screen does not abort an upload. */
    fun startSend(printer: PrinterStatus, job: PrintJob) {
        if (_send.value?.running == true) return
        _send.value = SendState(printer.name, job.name, 0, "Starting…", job = job)
        sendJob = scope.launch {
            try {
                hub.print(printer.accountId, printer.deviceId, job) { pct, status ->
                    _send.update { s -> s?.copy(percent = pct ?: s.percent, status = status ?: s.status) }
                }
                _send.update { it?.copy(percent = 100, status = "Print started", running = false, done = true) }
                refresh()
            } catch (e: CancellationException) {
                _send.update { it?.copy(running = false, error = "Cancelled") }
            } catch (e: Exception) {
                _send.update { it?.copy(running = false, error = e.message ?: e.javaClass.simpleName) }
            } finally {
                if (!isLive()) disconnect()
            }
        }
    }

    fun cancelSend() { sendJob?.cancel() }

    fun clearSend() { if (_send.value?.running != true) _send.value = null }

    /** Sends [command]; returns why it failed, or null when the printer took it. */
    suspend fun control(printer: PrinterStatus, command: PrinterCommand): String? = withContext(Dispatchers.Default) {
        try {
            hub.control(printer.accountId, printer.deviceId, command)
            scope.launch { delay(1500); refresh() }
            null
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            e.message ?: e.javaClass.simpleName
        }
    }

    /**
     * Pause or Resume from the notification, usually with the app closed. Checks the printer first
     * and only sends the command if it still fits; returns why it was not carried out, or null.
     */
    suspend fun controlFromNotification(key: String, command: PrinterCommand): String? = withContext(Dispatchers.Default) {
        hub.setAccounts(store.accounts.value)
        inUse.incrementAndGet() // another check ending meanwhile keeps the connections
        try {
            running.withLock {
                suspend fun check(): HubSnapshot = hub.refresh(20_000).also { _snapshot.value = it; notifier.process(it) }
                val now = check()
                // The key is "accountId/deviceId".
                now.problems.values.firstOrNull { key.startsWith(it.accountId + "/") }?.let { return@withContext it.message }
                val printer = now.printers.firstOrNull { it.key == key } ?: return@withContext "the printer is no longer on your accounts"
                when (lateCommand(printer.state, command)) {
                    LateCommand.ALREADY_DONE -> return@withContext null
                    LateCommand.TOO_LATE -> return@withContext "the printer is ${printer.state.label.lowercase()}"
                    LateCommand.SEND -> Unit
                }
                hub.control(printer.accountId, printer.deviceId, command)
                // Printers take a few seconds to report the change.
                repeat(4) {
                    delay(3000)
                    val state = check().printers.firstOrNull { it.key == key }?.state
                    if (state != null && state != printer.state) return@withContext null
                }
                "the printer hasn't confirmed it"
            }
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            e.message ?: e.javaClass.simpleName
        } finally {
            inUse.decrementAndGet()
            withContext(NonCancellable) { if (!inForeground()) dropConnections() }
        }
    }

    /** The camera of [printer], or null when the app cannot show one for it. Throws when it is switched off. */
    suspend fun camera(printer: PrinterStatus): CameraFeed? = hub.camera(printer.accountId, printer.deviceId)

    suspend fun files(printer: PrinterStatus): List<PrinterFile> = withContext(Dispatchers.Default) { hub.files(printer.accountId, printer.deviceId) }

    /** Starts [file] on [printer]; returns why it failed, or null. */
    suspend fun printFile(printer: PrinterStatus, file: PrinterFile): String? = withContext(Dispatchers.Default) {
        try {
            hub.printFile(printer.accountId, printer.deviceId, file)
            scope.launch { delay(1500); refresh() }
            null
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            e.message ?: e.javaClass.simpleName
        }
    }

    suspend fun history(printer: PrinterStatus): List<PastPrint> = connected { hub.history(printer.accountId, printer.deviceId) }

    /** What starting [job] on [printer] again needs. Throws with a readable message when the printer can't. */
    suspend fun reprint(printer: PrinterStatus, job: PastPrint): Reprint = connected {
        requireNoSend()
        hub.reprint(printer.accountId, printer.deviceId, job)
    }

    /** Starts [print] on [printer]; returns why it failed, or null. Leaving the screen doesn't cut it off halfway. */
    suspend fun printAgain(printer: PrinterStatus, print: Reprint, choice: ReprintChoice): String? = scope.async {
        try {
            connected {
                requireNoSend()
                hub.printAgain(printer.accountId, printer.deviceId, print, choice)
            }
            scope.launch { delay(1500); refresh() }
            null
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            e.message ?: e.javaClass.simpleName
        }
    }.await()

    /** Elegoo's cloud allows one messaging session, which a send needs until it ends. */
    private fun requireNoSend() {
        if (_send.value?.running == true) throw IOException("A file is being sent to a printer. Try again when it finishes.")
    }

    private val inUse = AtomicInteger()

    /** Runs [block], which may open connections, on a screen that keeps none open (Jobs). */
    private suspend fun <T> connected(block: suspend () -> T): T = withContext(Dispatchers.Default) {
        inUse.incrementAndGet()
        try {
            block()
        } finally {
            if (inUse.decrementAndGet() == 0 && !isLive()) disconnect()
        }
    }

    suspend fun timelapses(printer: PrinterStatus): List<Timelapse> = withContext(Dispatchers.Default) { hub.timelapses(printer.accountId, printer.deviceId) }

    /** [video] as a file on the phone; one copied before is used again. */
    suspend fun fetchTimelapse(context: Context, printer: PrinterStatus, video: Timelapse, onProgress: (Int?, String?) -> Unit): File = withContext(Dispatchers.IO) {
        TimelapseFiles.file(context, printer.key, video).also { target ->
            if (!target.exists()) TimelapseFiles.fetch(context, target) { part ->
                hub.downloadTimelapse(printer.accountId, printer.deviceId, video, part) { percent, status -> onProgress(percent, status) }
            }
        }
    }

    /** The ids of the accounts whose sign-in the service refuses right now. */
    suspend fun endedSignIns(): Set<String> = withContext(Dispatchers.Default) {
        hub.setAccounts(store.accounts.value)
        hub.endedSignIns(10_000)
    }

    fun refreshAsync() { scope.launch { refresh() } }

    /** Drops the open connections, unless a send or another request is using one; that then does it when it ends. */
    fun disconnect() { scope.launch { dropConnections() } }

    private suspend fun dropConnections() { if (_send.value?.running != true && inUse.get() == 0) hub.disconnect() }
}

data class SendState(
    val printer: String,
    val file: String,
    val percent: Int,
    val status: String,
    /** The file being sent; another one may be picked meanwhile. */
    val job: PrintJob,
    val running: Boolean = true,
    val done: Boolean = false,
    val error: String? = null,
)
