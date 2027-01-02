package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.source.FileBrowsable
import app.unifiedslicer.companion.core.source.HistoryCapable
import app.unifiedslicer.companion.core.model.PrinterFile
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.Reprint
import app.unifiedslicer.companion.core.model.ReprintChoice
import app.unifiedslicer.companion.core.source.ReprintCapable
import app.unifiedslicer.companion.core.source.Controllable
import app.unifiedslicer.companion.core.source.PrinterCommand
import app.unifiedslicer.companion.core.camera.CameraCapable
import app.unifiedslicer.companion.core.camera.CameraFeed
import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.Timelapse
import app.unifiedslicer.companion.core.net.AuthException
import app.unifiedslicer.companion.core.source.PartialRefreshException
import app.unifiedslicer.companion.core.source.PrintCapable
import app.unifiedslicer.companion.core.source.PrintJob
import app.unifiedslicer.companion.core.source.PrinterSource
import app.unifiedslicer.companion.core.source.SendProgress
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.source.TimelapseCapable
import app.unifiedslicer.companion.core.source.createSource
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.withTimeoutOrNull
import java.io.File
import java.util.concurrent.ConcurrentHashMap

/** Why an account's printers could not be read. */
data class AccountProblem(val accountId: String, val message: String, val signInExpired: Boolean)

data class HubSnapshot(
    val printers: List<PrinterStatus>,
    val problems: Map<String, AccountProblem>,
    val at: Long = System.currentTimeMillis(),
)

/**
 * Keeps one [PrinterSource] per account and refreshes them all in parallel. Accounts that fail
 * keep their last known printers so a dropped connection does not empty the list.
 */
class PrinterHub(private val ctx: SourceContext, private val factory: (Account, SourceContext) -> PrinterSource = ::createSource) {
    private val lock = Mutex()
    private val sources = LinkedHashMap<String, Pair<Account, PrinterSource>>()
    // Marks one stay of an account in [sources]. Unlike the source itself it survives [disconnect], whose
    // refreshes in progress still count; a removed or edited account gets a new one.
    private val stays = HashMap<String, Any>()
    // Written by the parallel refreshes below.
    private val lastGood = ConcurrentHashMap<String, List<PrinterStatus>>()

    /** Makes the hub follow [accounts]: new ones get a source, removed or edited ones are closed. */
    suspend fun setAccounts(accounts: List<Account>) = lock.withLock {
        val wanted = accounts.associateBy { it.id }
        sources.keys.toList().forEach { id ->
            val (old, src) = sources.getValue(id)
            val now = wanted[id]
            // A source that renewed its own token reports an updated account; only a real edit restarts it.
            if (now == null || (now != old && now != src.account)) {
                src.close()
                sources.remove(id)
                stays.remove(id)
                lastGood.remove(id)
            }
        }
        accounts.forEach { a ->
            if (a.id !in sources) {
                sources[a.id] = a to factory(a, ctx)
                stays[a.id] = Any()
            }
        }
        // Keep the user's order.
        val ordered = accounts.mapNotNull { a -> sources[a.id]?.let { a.id to it } }
        sources.clear(); ordered.forEach { (k, v) -> sources[k] = v }
    }

    suspend fun refresh(timeoutMs: Long = 25_000): HubSnapshot = coroutineScope {
        val current = lock.withLock { sources.map { (id, s) -> Triple(id, stays[id], s.second) } }
        val results = current.map { (id, stay, src) ->
            async {
                try {
                    val list = withTimeout(timeoutMs) { src.refresh() }
                    lock.withLock { if (stays[id] === stay) lastGood[id] = list }
                    id to Result.success(list)
                } catch (e: CancellationException) {
                    if (e is kotlinx.coroutines.TimeoutCancellationException) id to Result.failure(java.io.IOException("Timed out"))
                    else throw e
                } catch (e: Exception) {
                    id to Result.failure(e)
                }
            }
        }.awaitAll()
        val printers = mutableListOf<PrinterStatus>()
        val problems = mutableMapOf<String, AccountProblem>()
        // Accounts removed or replaced meanwhile don't come back with their old printers.
        val kept = lock.withLock { current.map { (id, stay, _) -> stays[id] === stay } }
        for ((id, r) in results.filterIndexed { i, _ -> kept[i] }) {
            r.onSuccess { printers += it }
            r.onFailure { e ->
                printers += lastGood[id].orEmpty().ifEmpty { (e as? PartialRefreshException)?.printers.orEmpty() }
                problems[id] = AccountProblem(id, e.message ?: e.javaClass.simpleName, e is AuthException)
            }
        }
        HubSnapshot(printers, problems)
    }

    /** Asks the services now which sign-ins they refuse. One that gives no answer in time isn't among them. */
    suspend fun endedSignIns(timeoutMs: Long): Set<String> = coroutineScope {
        val current = lock.withLock { sources.values.map { it.second }.filter { it.account !is LanPrinter } }
        current.map { src ->
            async {
                try {
                    withTimeoutOrNull(timeoutMs) { src.refresh() }
                    null
                } catch (e: AuthException) {
                    src.account.id
                } catch (e: CancellationException) {
                    throw e
                } catch (e: Exception) {
                    null // says nothing about the sign-in
                }
            }
        }.awaitAll().filterNotNull().toSet()
    }

    /** Sends [job] to a printer and starts it. Throws with a readable message on failure. */
    suspend fun print(accountId: String, deviceId: String, job: PrintJob, progress: SendProgress) {
        val src = lock.withLock { sources[accountId]?.second } ?: throw java.io.IOException("This printer is no longer on your accounts")
        val capable = src as? PrintCapable ?: throw java.io.IOException("${src.account.kindLabel} printers cannot be sent prints from this app")
        capable.print(deviceId, job, progress)
    }

    /** Sends [command] to a printer. Throws with a readable message when it is refused. */
    suspend fun control(accountId: String, deviceId: String, command: PrinterCommand) {
        val src = lock.withLock { sources[accountId]?.second } ?: throw java.io.IOException("This printer is no longer on your accounts")
        val target = src as? Controllable ?: throw java.io.IOException("${src.account.kindLabel} printers cannot be controlled from this app")
        target.control(deviceId, command)
    }

    /** The camera of a printer, or null when this app cannot show one for it. */
    suspend fun camera(accountId: String, deviceId: String): CameraFeed? {
        val src = lock.withLock { sources[accountId]?.second }
        return (src as? CameraCapable)?.camera(deviceId)
    }

    /** Files kept on a printer; throws when the printer cannot list them. */
    suspend fun files(accountId: String, deviceId: String): List<PrinterFile> = browsable(accountId).files(deviceId)

    suspend fun printFile(accountId: String, deviceId: String, file: PrinterFile) = browsable(accountId).printFile(deviceId, file)

    /** Past prints, newest first; throws when the service keeps no history this app can read. */
    suspend fun history(accountId: String, deviceId: String): List<PastPrint> {
        val src = source(accountId)
        return (src as? HistoryCapable ?: throw java.io.IOException("${src.account.kindLabel} keeps no print history this app can read")).history(deviceId)
    }

    /** Timelapses kept by a printer, newest first. */
    suspend fun timelapses(accountId: String, deviceId: String): List<Timelapse> = withTimelapses(accountId).timelapses(deviceId)

    suspend fun downloadTimelapse(accountId: String, deviceId: String, video: Timelapse, target: File, progress: SendProgress) =
        withTimelapses(accountId).downloadTimelapse(deviceId, video, target, progress)

    private suspend fun withTimelapses(accountId: String): TimelapseCapable {
        val src = source(accountId)
        return src as? TimelapseCapable ?: throw java.io.IOException("${src.account.kindLabel} offers no timelapses to this app")
    }

    /** What starting [job] again needs; throws when the printer can't. */
    suspend fun reprint(accountId: String, deviceId: String, job: PastPrint): Reprint = reprinter(accountId).reprint(deviceId, job)

    suspend fun printAgain(accountId: String, deviceId: String, print: Reprint, choice: ReprintChoice) =
        reprinter(accountId).printAgain(deviceId, print, choice)

    private suspend fun reprinter(accountId: String): ReprintCapable {
        val src = source(accountId)
        return src as? ReprintCapable ?: throw java.io.IOException("${src.account.kindLabel} prints cannot be started again from this app")
    }

    private suspend fun source(accountId: String) =
        lock.withLock { sources[accountId]?.second } ?: throw java.io.IOException("This printer is no longer on your accounts")

    private suspend fun browsable(accountId: String): FileBrowsable {
        val src = source(accountId)
        return src as? FileBrowsable ?: throw java.io.IOException("${src.account.kindLabel} printers cannot list their files in this app")
    }

    /** Drops open connections (e.g. when the app goes to the background); the next refresh reconnects. */
    suspend fun disconnect() = lock.withLock {
        sources.keys.toList().forEach { id ->
            val (_, src) = sources.getValue(id)
            src.close()
            sources[id] = src.account to factory(src.account, ctx)
        }
    }

    suspend fun close() = lock.withLock {
        sources.values.forEach { it.second.close() }
        sources.clear()
        stays.clear()
    }
}
