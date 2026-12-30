package app.unifiedslicer.companion.ui

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.lazy.grid.rememberLazyGridState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.outlined.FileDownload
import androidx.compose.material.icons.outlined.Search
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import app.unifiedslicer.companion.core.search.ModelHit
import app.unifiedslicer.companion.core.search.ModelSearch
import app.unifiedslicer.companion.core.search.ModelSite
import app.unifiedslicer.companion.core.search.SearchState
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.color
import coil3.compose.AsyncImage

/** The search box on Discover. [query] is what the results on screen are for, null when there are none. */
@Composable
fun ModelSearchField(query: String?, onSearch: (String) -> Unit, onClear: () -> Unit, modifier: Modifier = Modifier) {
    var text by rememberSaveable(query) { mutableStateOf(query.orEmpty()) }
    val focus = LocalFocusManager.current
    val studio = LocalStudio.current
    fun clear() { text = ""; focus.clearFocus(); onClear() }
    // Back leaves the results before it leaves the app.
    BackHandler(enabled = query != null) { clear() }
    OutlinedTextField(
        value = text,
        onValueChange = { text = it },
        placeholder = { Text("Search models on all sites") },
        leadingIcon = { Icon(Icons.Outlined.Search, null) },
        trailingIcon = if (text.isNotEmpty() || query != null) {
            { IconButton(onClick = ::clear) { Icon(Icons.Filled.Close, "Clear search") } }
        } else null,
        singleLine = true,
        shape = RoundedCornerShape(14.dp),
        colors = OutlinedTextFieldDefaults.colors(
            unfocusedContainerColor = studio.panel, focusedContainerColor = studio.panel, unfocusedBorderColor = studio.hairline,
        ),
        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
        keyboardActions = KeyboardActions(onSearch = { if (text.isNotBlank()) { focus.clearFocus(); onSearch(text) } }),
        modifier = modifier.fillMaxWidth(),
    )
}

/** Search results of every site mixed, or of the one picked. Scrolling to the end loads more. */
@Composable
fun ModelResults(state: SearchState, search: ModelSearch, onOpen: (ModelHit) -> Unit) {
    val studio = LocalStudio.current
    var site by rememberSaveable { mutableStateOf<ModelSite?>(null) }
    val sites = listOf(null) + ModelSite.entries
    val hits = remember(state.hits, site) { state.hits.filter { site == null || it.site == site } }
    val failed = state.failed.filter { site == null || it == site }
    // A new search or another site starts at the top.
    val grid = key(state.query, site) { rememberLazyGridState() }
    LaunchedEffect(grid, state.loading, state.next) {
        withFrameNanos { } // let the grid lay out the results that just arrived
        snapshotFlow { (grid.layoutInfo.visibleItemsInfo.lastOrNull()?.index ?: 0) >= grid.layoutInfo.totalItemsCount - 6 }
            .collect { nearEnd -> if (nearEnd) search.more(site) }
    }

    Column(Modifier.fillMaxSize().padding(horizontal = 20.dp)) {
        PillTabs(sites.map { it?.title ?: "All" }, sites.indexOf(site), onSelect = { site = sites[it] })
        LazyVerticalGrid(
            GridCells.Adaptive(150.dp), Modifier.fillMaxSize(), grid,
            contentPadding = PaddingValues(top = 12.dp, bottom = 24.dp),
            verticalArrangement = Arrangement.spacedBy(10.dp), horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            if (failed.isNotEmpty()) item(key = "failed", span = { GridItemSpan(maxLineSpan) }) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("No answer from ${failed.joinToString { it.title }}.", Modifier.weight(1f),
                        style = MaterialTheme.typography.bodySmall, color = studio.warn)
                    TextButton(onClick = search::retry, enabled = !state.loading) { Text("Try again") }
                }
            }
            items(hits, key = { it.key }) { ModelCard(it) { onOpen(it) } }
            when {
                state.loading -> item(key = "loading", span = { GridItemSpan(maxLineSpan) }) {
                    Box(Modifier.fillMaxWidth().padding(24.dp), contentAlignment = Alignment.Center) { CircularProgressIndicator(Modifier.size(28.dp)) }
                }
                hits.isEmpty() && failed.isEmpty() && state.loadable(site).isEmpty() -> item(key = "none", span = { GridItemSpan(maxLineSpan) }) {
                    Text("No models found for “${state.query}”.", style = MaterialTheme.typography.bodyMedium, color = studio.muted)
                }
            }
        }
    }
}

@Composable
private fun ModelCard(hit: ModelHit, onClick: () -> Unit) {
    val studio = LocalStudio.current
    // The site's small picture; the full one if the site won't give it.
    var picture by remember(hit.key) { mutableStateOf(hit.thumbnail ?: hit.image) }
    Panel(Modifier.fillMaxWidth(), onClick) {
        Column {
            AsyncImage(
                model = picture,
                contentDescription = null,
                onError = { if (picture != hit.image) picture = hit.image },
                contentScale = ContentScale.Crop,
                modifier = Modifier.fillMaxWidth().aspectRatio(4f / 3f).background(MaterialTheme.colorScheme.surfaceContainerHigh),
            )
            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                // Two lines even for a short name, so the cards of a row are the same height.
                Text(hit.title, style = MaterialTheme.typography.titleSmall, minLines = 2, maxLines = 2, overflow = TextOverflow.Ellipsis)
                Text(hit.author, style = MaterialTheme.typography.bodySmall, color = studio.muted, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    BrandDot(hit.site.brand.color())
                    Text(hit.site.title, Modifier.weight(1f), style = MaterialTheme.typography.bodySmall, color = studio.muted,
                        maxLines = 1, overflow = TextOverflow.Ellipsis)
                    hit.downloads?.let {
                        Icon(Icons.Outlined.FileDownload, "Downloads", Modifier.size(14.dp), tint = studio.muted)
                        Text(formatCount(it), style = MaterialTheme.typography.bodySmall, color = studio.muted)
                    }
                }
            }
        }
    }
}
