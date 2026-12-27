package app.unifiedslicer.companion.data

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import org.json.JSONArray
import org.json.JSONObject

enum class AlertKind { FINISHED, FAILED, PAUSED, ERROR }

/** One entry on the Alerts screen. [snoozedUntil] hides it until then (epoch ms; 0 = shown). */
data class AppAlert(
    val id: String,
    val printerKey: String,
    val printerName: String,
    val kind: AlertKind,
    val title: String,
    val text: String,
    val at: Long,
    val snoozedUntil: Long = 0,
) {
    fun visible(now: Long) = snoozedUntil <= now
}

/**
 * The alerts the app raised, newest first, kept on the phone so they survive restarts. Works
 * like the phone's own notifications: clear one, clear all, or snooze one for a while.
 */
class AlertStore(context: Context) {
    private val prefs = context.getSharedPreferences("alerts", Context.MODE_PRIVATE)
    private val _alerts = MutableStateFlow(load())
    val alerts: StateFlow<List<AppAlert>> = _alerts.asStateFlow()

    @Synchronized
    fun add(alert: AppAlert) = save((listOf(alert) + _alerts.value).take(MAX))

    /** Removes [ids] and returns what was removed, for undo. */
    @Synchronized
    fun remove(ids: Set<String>): List<AppAlert> {
        val (gone, kept) = _alerts.value.partition { it.id in ids }
        save(kept)
        return gone
    }

    /** Puts back alerts that were removed. */
    @Synchronized
    fun restore(list: List<AppAlert>) {
        val have = _alerts.value.map { it.id }.toSet()
        save((_alerts.value + list.filter { it.id !in have }).sortedByDescending { it.at })
    }

    @Synchronized
    fun snooze(id: String, until: Long) = save(_alerts.value.map { if (it.id == id) it.copy(snoozedUntil = until) else it })

    private fun save(list: List<AppAlert>) {
        _alerts.value = list
        val arr = JSONArray()
        list.forEach { a ->
            arr.put(
                JSONObject().put("id", a.id).put("printer", a.printerKey).put("name", a.printerName).put("kind", a.kind.name)
                    .put("title", a.title).put("text", a.text).put("at", a.at).put("snooze", a.snoozedUntil),
            )
        }
        prefs.edit().putString("list", arr.toString()).apply()
    }

    private fun load(): List<AppAlert> = runCatching {
        val arr = JSONArray(prefs.getString("list", "[]"))
        (0 until arr.length()).mapNotNull { i ->
            val o = arr.getJSONObject(i)
            val kind = runCatching { AlertKind.valueOf(o.getString("kind")) }.getOrNull() ?: return@mapNotNull null
            AppAlert(
                o.getString("id"), o.getString("printer"), o.optString("name"), kind,
                o.optString("title"), o.optString("text"), o.optLong("at"), o.optLong("snooze"),
            )
        }
    }.getOrDefault(emptyList())

    private companion object {
        const val MAX = 100
    }
}
