package app.unifiedslicer.companion.core.search

import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

/** What the user searched for and what has come back so far. */
data class SearchState(
    val query: String,
    /** Results in the order shown. New ones are only added at the end, so nothing moves under a finger. */
    val hits: List<ModelHit> = emptyList(),
    /** The next page to ask each site for; a site that has no more is gone from here. */
    val next: Map<ModelSite, Int> = ModelSite.entries.associateWith { 0 },
    /** Sites that didn't answer their last request. */
    val failed: Set<ModelSite> = emptySet(),
    val loading: Boolean = false,
    /** Which request this is, so a late answer to an older one can be told apart. */
    internal val run: Int = 0,
) {
    /** The sites a further page can be loaded from, out of [site] or all; failed ones wait for a retry. */
    fun loadable(site: ModelSite?): Set<ModelSite> = next.keys.filterTo(mutableSetOf()) { it !in failed && (site == null || it == site) }
}

/**
 * Searches every [ModelSite] at once. The results outlive the screen, so coming back from a
 * model's page finds them as they were. Call it from one thread.
 */
class ModelSearch(private val scope: CoroutineScope, private val fetch: suspend (ModelSite, String, Int) -> ModelPage) {
    private val _state = MutableStateFlow<SearchState?>(null)
    /** Null until something is searched for. */
    val state: StateFlow<SearchState?> = _state.asStateFlow()
    private var job: Job? = null
    private var runs = 0

    fun search(text: String) {
        val query = text.trim()
        if (query.isEmpty()) return
        start(SearchState(query), ModelSite.entries.toSet())
    }

    /** Loads the next page of [site], or of all sites. */
    fun more(site: ModelSite?) {
        val now = _state.value ?: return
        val from = now.loadable(site)
        if (!now.loading && from.isNotEmpty()) start(now, from)
    }

    fun retry() {
        val now = _state.value ?: return
        if (!now.loading && now.failed.isNotEmpty()) start(now.copy(failed = emptySet()), now.failed)
    }

    fun clear() {
        job?.cancel()
        _state.value = null
    }

    private fun start(from: SearchState, sites: Set<ModelSite>) {
        job?.cancel()
        val begun = from.copy(loading = true, run = ++runs)
        _state.value = begun
        job = scope.launch {
            val pages = sites.map { site ->
                async {
                    site to try {
                        fetch(site, begun.query, begun.next.getValue(site))
                    } catch (e: CancellationException) {
                        throw e
                    } catch (e: Exception) {
                        null
                    }
                }
            }.awaitAll().toMap()
            val found = begun.copy(
                hits = (begun.hits + interleave(pages.values.map { it?.hits.orEmpty() })).distinctBy { it.key },
                next = begun.next.mapNotNull { (site, page) ->
                    val got = pages[site]
                    if (got == null) site to page else if (got.more) site to page + 1 else null
                }.toMap(),
                failed = begun.failed + pages.filterValues { it == null }.keys,
                loading = false,
            )
            // A newer search or a clear has replaced this one: drop what it found.
            _state.update { if (it?.run == begun.run) found else it }
        }
    }
}

/** The first of each list, then the second of each, and so on. */
internal fun <T> interleave(lists: List<List<T>>): List<T> =
    (0 until (lists.maxOfOrNull { it.size } ?: 0)).flatMap { i -> lists.mapNotNull { it.getOrNull(i) } }
