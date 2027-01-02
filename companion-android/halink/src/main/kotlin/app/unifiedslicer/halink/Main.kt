package app.unifiedslicer.halink

import app.unifiedslicer.companion.core.PrinterHub
import app.unifiedslicer.companion.core.handoff.SignInHandoff
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.net.defaultHttpClient
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.net.str
import app.unifiedslicer.companion.core.source.Control
import app.unifiedslicer.companion.core.source.PrinterCommand
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.source.controlsFor
import app.unifiedslicer.companion.core.model.ElegooAccount
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeoutOrNull
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import java.io.IOException
import java.nio.file.Path
import kotlin.io.path.exists
import kotlin.io.path.readLines
import kotlin.io.path.writeLines
import kotlin.io.path.writeText
import kotlin.system.exitProcess

/** See docs/HLSD/home-assistant-link.md. Settings come from the environment (the systemd unit). */
fun main() {
    fun env(name: String) = System.getenv(name) ?: run { log("$name is not set"); exitProcess(2) }
    val link = Link(Path.of(env("STATE_DIR")), Path.of(env("INBOX_DIR")), env("MQTT_URL"), env("MQTT_USER"), env("MQTT_PASSWORD"))
    Runtime.getRuntime().addShutdownHook(Thread { link.broker.close() })
    runBlocking { link.run() }
}

private class Command(val action: Action, val slug: String?, val name: String?)

class Link(stateDir: Path, private val inboxDir: Path, mqttUrl: String, user: String, password: String) {
    private val accounts = AccountFile(stateDir.resolve("accounts.json"))
    private val http = defaultHttpClient()
    private val hub = PrinterHub(SourceContext(http, onAccountUpdated = { a -> accounts.change { l -> l.map { if (it.id == a.id) a else it } } }))
    private val inbox = Inbox(inboxDir, accounts, SignInHandoff(http))
    private val commands = Channel<Command>(16)
    private val announcer = Announcer()
    private val staleness = Staleness()
    private var printers = emptyList<PrinterStatus>()

    /** Discovery topics announced so far, so a printer that is gone can be taken out of Home Assistant. */
    private val topicsFile = stateDir.resolve("topics")
    private var topics: Set<String> = if (topicsFile.exists()) topicsFile.readLines().toSet() else emptySet()

    val broker = Broker(mqttUrl, user, password) { topic, text -> receive(topic, text) }

    private fun receive(topic: String, text: String) {
        val cmd = if (topic == HomeAssistant.COMMAND) parseJson(text).let { j -> Action.of(j.str("action"))?.let { Command(it, null, j.str("printer")) } }
        else Action.of(text)?.let { Command(it, HomeAssistant.slugOf(topic), null) }
        cmd?.let { commands.trySend(it) }
    }

    suspend fun run() {
        hub.setAccounts(accounts.all())
        log("Started with ${accounts.all().size} accounts and printers")
        var nextRefresh = 0L
        while (true) {
            val told = inbox.poll()
            if (told != null) hub.setAccounts(accounts.all())
            if (told != null || System.currentTimeMillis() >= nextRefresh) {
                if (broker.ready() || told != null) refresh(told)
                nextRefresh = System.currentTimeMillis() + if (printers.any { it.state.active }) ACTIVE_MS else IDLE_MS
            }
            withTimeoutOrNull(1_000) { commands.receive() }?.let {
                execute(it)
                nextRefresh = System.currentTimeMillis() + 3_000
            }
        }
    }

    private suspend fun refresh(told: String?) {
        var snap = hub.refresh()
        val extra = redundantElegoo(accounts.all(), snap)
        if (extra.isNotEmpty()) {
            accounts.change { it - extra.toSet() }
            hub.setAccounts(accounts.all())
            val ids = extra.map { it.id }.toSet()
            snap = snap.copy(printers = snap.printers.filter { it.accountId !in ids })
        }
        val lan = accounts.all().filterIsInstance<LanPrinter>().map { it.id }.toSet()
        printers = mergePrinters(staleness.apply(snap), lan)

        val problem = snap.problems.values.joinToString("; ") { p ->
            val label = accounts.all().firstOrNull { it.id == p.accountId }?.kindLabel ?: "A service"
            if (p.signInExpired) "$label: sign-in expired, sync accounts again" else "$label: ${p.message}"
        }.take(250).ifEmpty { "None found" }

        val discovery = HomeAssistant.linkDiscovery().toMutableMap()
        for (p in printers) {
            discovery += HomeAssistant.discovery(p, canControl(p))
            broker.retain(HomeAssistant.stateTopic(HomeAssistant.slug(p.deviceId)), HomeAssistant.state(p).toString())
        }
        discovery.forEach { (topic, json) -> broker.retain(topic, json.toString()) }
        // Only when everything was read: a printer missing because its account failed isn't gone.
        // Temperatures a printer stops reporting while off stay too.
        if (snap.problems.isEmpty()) {
            val slugs = printers.map { HomeAssistant.slug(it.deviceId) }
            val gone = topics.filter { t -> t !in discovery && slugs.none { "/${it}_" in t } }
            gone.forEach { broker.retain(it, "") }
            topics = topics - gone.toSet()
        }
        if (!topics.containsAll(discovery.keys) || topics.size != topicsOnDisk) {
            topics = topics + discovery.keys
            topicsFile.writeLines(topics)
            topicsOnDisk = topics.size
        }
        broker.retain(HomeAssistant.SUMMARY, buildJsonObject { put("summary", summary(printers)); put("problem", problem) }.toString())
        announcer.update(printers).forEach(broker::say)

        if (told != null) {
            log(told)
            val list = printers.joinToString("\n") { "  ${it.name} (${it.via}): ${describe(it)}" }.ifEmpty { "  none" }
            inboxDir.resolve("result.txt").writeText("$told\nPrinters now:\n$list\nProblems: $problem\n")
        }
    }

    private var topicsOnDisk = topics.size

    /** Elegoo's cloud takes commands only through a messaging library this service doesn't have. */
    private fun canControl(p: PrinterStatus): Boolean =
        accounts.all().firstOrNull { it.id == p.accountId }?.let { it !is ElegooAccount && Control.PAUSE in controlsFor(it) } ?: false

    private suspend fun execute(c: Command) {
        refresh(null) // the last look may be a minute old
        val among = if (c.slug == null) printers else printers.filter { HomeAssistant.slug(it.deviceId) == c.slug }
        val choice = choose(c.action, c.name, among)
        val p = choice.target ?: return broker.say(choice.problem.orEmpty())
        if (!canControl(p)) return broker.say("I can't ${c.action.verb} ${p.name} from here.")
        try {
            if (c.action == Action.PAUSE) announcer.expectPause(p.deviceId)
            hub.control(p.accountId, p.deviceId, if (c.action == Action.PAUSE) PrinterCommand.Pause else PrinterCommand.Resume)
            log("Sent ${c.action.verb} to ${p.name}")
        } catch (e: IOException) {
            log("${c.action.verb} on ${p.name} failed: ${e.message}")
            broker.say("There was a problem asking ${p.name} to ${c.action.verb}. ${e.message}")
        }
    }

    private companion object {
        const val ACTIVE_MS = 15_000L
        const val IDLE_MS = 60_000L
    }
}
