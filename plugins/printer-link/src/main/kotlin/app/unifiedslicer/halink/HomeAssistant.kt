package app.unifiedslicer.halink

import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonObjectBuilder
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import kotlinx.serialization.json.putJsonArray
import kotlinx.serialization.json.putJsonObject
import kotlinx.serialization.json.add
import kotlin.math.roundToInt

/** The MQTT topics and discovery messages that make printers appear in Home Assistant. */
object HomeAssistant {
    const val BASE = "unified_slicer"
    const val STATUS = "$BASE/status"
    const val ANNOUNCE = "$BASE/announce"
    /** Commands for whichever printer is printing, or one named in the message. */
    const val COMMAND = "$BASE/command"
    const val SUMMARY = "$BASE/summary"
    private const val PREFIX = "homeassistant"

    fun slug(deviceId: String) = deviceId.lowercase().replace(Regex("[^a-z0-9]+"), "_").trim('_').ifEmpty { "printer" }
    fun stateTopic(slug: String) = "$BASE/printer/$slug/state"
    fun commandTopic(slug: String) = "$BASE/printer/$slug/set"
    fun slugOf(commandTopic: String) = commandTopic.split('/').getOrNull(2)

    fun state(p: PrinterStatus): JsonObject = buildJsonObject {
        put("status", describe(p))
        put("state", p.state.label)
        put("stage", p.stage)
        put("progress", p.progress)
        put("minutes_left", p.remainingSeconds?.let { (it + 59) / 60 })
        put("layer", p.layer)
        put("total_layers", p.totalLayers)
        put("file", p.file)
        put("nozzle", p.nozzle?.current?.roundToInt())
        put("bed", p.bed?.current?.roundToInt())
        put("chamber", p.chamber?.current?.roundToInt())
        put("alert", p.alert)
        put("source", p.via)
    }

    /** Discovery topic to message. Temperatures only for printers that report them. */
    fun discovery(p: PrinterStatus, canPause: Boolean): Map<String, JsonObject> {
        val slug = slug(p.deviceId)
        val out = LinkedHashMap<String, JsonObject>()
        fun add(component: String, key: String, name: String, more: JsonObjectBuilder.() -> Unit) {
            out["$PREFIX/$component/$BASE/${slug}_$key/config"] = buildJsonObject {
                common("${slug}_$key", name)
                putJsonObject("device") {
                    putJsonArray("identifiers") { add("${BASE}_$slug") }
                    put("name", p.name)
                    put("manufacturer", p.brand.label)
                    if (p.model.isNotEmpty()) put("model", p.model)
                }
                more()
            }
        }
        fun sensor(key: String, name: String, icon: String?, unit: String? = null, deviceClass: String? = null) = add("sensor", key, name) {
            put("state_topic", stateTopic(slug))
            // Home Assistant reads "None" as unknown.
            put("value_template", "{{ value_json.$key }}")
            icon?.let { put("icon", it) }
            unit?.let { put("unit_of_measurement", it); put("state_class", "measurement") }
            deviceClass?.let { put("device_class", it) }
            if (key == "status") put("json_attributes_topic", stateTopic(slug))
        }
        sensor("status", "Print status", "mdi:printer-3d")
        sensor("state", "State", "mdi:printer-3d-nozzle")
        sensor("progress", "Progress", "mdi:percent", "%")
        sensor("minutes_left", "Time left", null, "min", "duration")
        sensor("layer", "Layer", "mdi:layers")
        sensor("file", "File", "mdi:file")
        if (p.nozzle != null) sensor("nozzle", "Nozzle", null, "°C", "temperature")
        if (p.bed != null) sensor("bed", "Bed", null, "°C", "temperature")
        if (p.chamber != null) sensor("chamber", "Chamber", null, "°C", "temperature")
        if (canPause) for ((action, name, icon) in listOf(Triple("pause", "Pause print", "mdi:pause"), Triple("resume", "Resume print", "mdi:play")))
            add("button", action, name) {
                put("command_topic", commandTopic(slug))
                put("payload_press", action)
                put("icon", icon)
            }
        return out
    }

    /** The entities of the link itself: one answer for all printers, and what needs fixing. */
    fun linkDiscovery(): Map<String, JsonObject> {
        fun JsonObjectBuilder.link() = putJsonObject("device") {
            putJsonArray("identifiers") { add(BASE) }
            put("name", "3D printers")
            put("manufacturer", "Unified Slicer")
        }
        return mapOf(
            "$PREFIX/sensor/$BASE/summary/config" to buildJsonObject {
                common("summary", "Print summary"); link()
                put("default_entity_id", "sensor.printer_summary")
                put("state_topic", SUMMARY); put("value_template", "{{ value_json.summary }}"); put("icon", "mdi:printer-3d")
            },
            "$PREFIX/sensor/$BASE/problem/config" to buildJsonObject {
                common("problem", "Connection problem"); link()
                put("entity_category", "diagnostic")
                put("state_topic", SUMMARY); put("value_template", "{{ value_json.problem }}"); put("icon", "mdi:lan-disconnect")
            },
        )
    }

    private fun JsonObjectBuilder.common(id: String, name: String) {
        put("unique_id", "${BASE}_$id")
        put("name", name)
        put("availability_topic", STATUS)
        putJsonObject("origin") { put("name", "Unified Slicer printer link") }
    }
}

enum class Action(val verb: String) {
    PAUSE("pause"), RESUME("resume");

    fun fits(s: PrinterState) = if (this == PAUSE) s == PrinterState.PRINTING || s == PrinterState.PREPARING else s == PrinterState.PAUSED

    companion object { fun of(text: String?) = entries.firstOrNull { it.verb == text?.trim()?.lowercase() } }
}

/** Which printer a spoken command means: [target], or else what to say instead. */
class Choice(val target: PrinterStatus?, val problem: String?)

fun choose(action: Action, named: String?, printers: List<PrinterStatus>): Choice {
    fun plain(s: String) = s.lowercase().replace(Regex("[^a-z0-9]"), "")
    val want = named?.let(::plain).orEmpty()
    val among = if (want.isEmpty()) printers else printers.filter { want in plain(it.name) || want in plain(it.model) }
    if (among.isEmpty()) return Choice(null, if (want.isEmpty()) "No printers are connected." else "I don't know a printer called $named.")
    val fit = among.filter { action.fits(it.state) }
    return when (fit.size) {
        1 -> Choice(fit[0], null)
        0 -> Choice(null, if (action == Action.PAUSE) "There's no running print to pause." else "There's no paused print to resume.")
        else -> Choice(null, "More than one fits: ${joinNames(fit.map { it.name })}. Say which printer to ${action.verb}.")
    }
}
