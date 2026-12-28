package app.unifiedslicer.companion.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.widget.WidgetKeeper

/** Shown above the printers after an app update took the widget off the home screen. */
@Composable
fun WidgetBanner(widgets: WidgetKeeper, modifier: Modifier = Modifier) {
    val lost by widgets.lost.collectAsStateWithLifecycle()
    if (!lost) return
    Panel(modifier.fillMaxWidth()) {
        Column(Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp, bottom = 8.dp)) {
            Text("The update removed your widget", style = MaterialTheme.typography.titleSmall)
            Text(
                if (widgets.canPutBack) "Put the printer widget back on your home screen?" else "Add it again from your phone's widget list.",
                style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.muted,
            )
            Row(Modifier.align(Alignment.End), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                TextButton(onClick = { widgets.dismiss() }) { Text("Dismiss") }
                if (widgets.canPutBack) Button(onClick = { widgets.putBack() }) { Text("Put it back") }
            }
        }
    }
}
