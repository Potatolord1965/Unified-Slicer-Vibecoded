package app.unifiedslicer.companion.ui

import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.OpenInNew
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.ArrowDropDown
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.KeyboardArrowLeft
import androidx.compose.material.icons.filled.KeyboardArrowRight
import androidx.compose.material.icons.filled.KeyboardArrowUp
import androidx.compose.material.icons.filled.Pause
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Remove
import androidx.compose.material.icons.filled.Stop
import androidx.compose.material.icons.outlined.Home
import androidx.compose.material.icons.outlined.Info
import androidx.compose.material.icons.outlined.LightMode
import androidx.compose.material.icons.outlined.LockOpen
import androidx.compose.material.icons.outlined.Speed
import androidx.compose.material.icons.outlined.WarningAmber
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.Stable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableDoubleStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.model.Temperature
import app.unifiedslicer.companion.core.source.Control
import app.unifiedslicer.companion.core.source.PrinterCommand
import app.unifiedslicer.companion.core.source.SpeedLevel
import app.unifiedslicer.companion.ui.theme.LocalStudio
import app.unifiedslicer.companion.ui.theme.NumberStyle
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlin.math.roundToInt

/** Runs one command at a time and keeps the last failure for the screen to show. */
@Stable
class CommandRunner(private val scope: CoroutineScope, private val send: suspend (PrinterCommand) -> String?) {
    var busy by mutableStateOf(false)
        private set
    var error by mutableStateOf<String?>(null)
        private set

    /** Returns whether [command] was sent on; [onRefused] is called when it then fails. */
    fun run(command: PrinterCommand, onRefused: () -> Unit = {}): Boolean {
        if (busy) return false
        busy = true
        error = null
        scope.launch {
            try {
                error = send(command)
                if (error != null) onRefused()
            } finally {
                busy = false
            }
        }
        return true
    }
}

@Composable
fun rememberCommandRunner(key: String, send: suspend (PrinterCommand) -> String?): CommandRunner {
    val scope = rememberCoroutineScope()
    return remember(key) { CommandRunner(scope, send) }
}

/** The row under the camera: Pause/Resume, Stop, Light and Speed, each where the printer has it. */
@Composable
fun ControlRow(p: PrinterStatus, controls: Set<Control>, commands: CommandRunner, askStop: Boolean = false) {
    // Saved, so coming back to the page does not ask again.
    var confirmStop by rememberSaveable { mutableStateOf(askStop) }
    var speedMenu by remember { mutableStateOf(false) }
    val paused = p.state == PrinterState.PAUSED
    val online = p.state != PrinterState.OFFLINE
    val canToggle = !commands.busy && if (paused) Control.RESUME in controls else Control.PAUSE in controls && p.state == PrinterState.PRINTING
    val canStop = !commands.busy && Control.STOP in controls && p.state.active
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        if (Control.PAUSE in controls) RowButton(
            if (paused) "Resume" else "Pause", if (paused) Icons.Filled.PlayArrow else Icons.Filled.Pause, canToggle, primary = true,
            modifier = Modifier.weight(1f),
        ) { commands.run(if (paused) PrinterCommand.Resume else PrinterCommand.Pause) }
        if (Control.STOP in controls) RowButton("Stop", Icons.Filled.Stop, canStop, modifier = Modifier.weight(1f)) { confirmStop = true }
        if (Control.LIGHT in controls) RowButton(
            "Light", Icons.Outlined.LightMode, online && !commands.busy, selected = p.light == true, modifier = Modifier.weight(1f),
        ) { commands.run(PrinterCommand.Light(p.light != true)) }
        if (Control.SPEED in controls) Box(Modifier.weight(1f)) {
            RowButton(
                SpeedLevel.of(p.speedLevel)?.label ?: "Speed", Icons.Outlined.Speed, p.state.active && !commands.busy,
                trailing = Icons.Filled.ArrowDropDown, modifier = Modifier.fillMaxWidth(),
            ) { speedMenu = true }
            DropdownMenu(expanded = speedMenu, onDismissRequest = { speedMenu = false }) {
                SpeedLevel.entries.forEach { level ->
                    DropdownMenuItem(
                        text = { Text(level.label + if (p.speedLevel == level.level) "  ✓" else "") },
                        onClick = { speedMenu = false; commands.run(PrinterCommand.Speed(level)) },
                    )
                }
            }
        }
    }
    commands.error?.let {
        Text(it, Modifier.fillMaxWidth().padding(top = 8.dp), style = MaterialTheme.typography.bodySmall, color = LocalStudio.current.bad)
    }
    // Not once the print has ended, also while the question is open.
    if (confirmStop && Control.STOP in controls && p.state.active) AlertDialog(
        onDismissRequest = { confirmStop = false },
        title = { Text("Stop this print?") },
        text = { Text("A stopped print cannot be resumed.") },
        confirmButton = {
            TextButton(onClick = { confirmStop = false; commands.run(PrinterCommand.Stop) }) { Text("Stop", color = LocalStudio.current.bad) }
        },
        dismissButton = { TextButton(onClick = { confirmStop = false }) { Text("Keep printing") } },
    )
}

/** Under the control row while a Bambu print runs: [onOpen] opens Bambu Handy, which skips the objects. */
@Composable
fun SkipObjectsRow(onOpen: () -> Unit) {
    val studio = LocalStudio.current
    Panel(Modifier.fillMaxWidth(), onClick = onOpen) {
        Row(Modifier.padding(horizontal = 16.dp, vertical = 12.dp), verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text("Skip objects", style = MaterialTheme.typography.titleSmall)
                Text("Opens Bambu Handy to pick them", style = MaterialTheme.typography.bodySmall, color = studio.muted)
            }
            Icon(Icons.AutoMirrored.Outlined.OpenInNew, null, Modifier.size(18.dp), tint = studio.muted)
        }
    }
}

@Composable
private fun RowButton(
    label: String,
    icon: ImageVector,
    enabled: Boolean,
    modifier: Modifier = Modifier,
    primary: Boolean = false,
    selected: Boolean = false,
    trailing: ImageVector? = null,
    onClick: () -> Unit,
) {
    val studio = LocalStudio.current
    val bg = when {
        primary && enabled -> MaterialTheme.colorScheme.primary
        selected -> MaterialTheme.colorScheme.surfaceContainerHighest
        else -> studio.panel
    }
    val fg = when {
        primary && enabled -> MaterialTheme.colorScheme.onPrimary
        enabled -> MaterialTheme.colorScheme.onSurface
        else -> studio.muted.copy(alpha = 0.6f)
    }
    Column(
        modifier.heightIn(min = 56.dp).clip(RoundedCornerShape(14.dp)).background(bg)
            .clickable(enabled = enabled, role = Role.Button, onClick = onClick).padding(vertical = 8.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
    ) {
        Icon(icon, null, Modifier.size(20.dp), tint = fg)
        Spacer(Modifier.height(3.dp))
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(label, style = MaterialTheme.typography.labelMedium, color = fg, maxLines = 1)
            trailing?.let { Icon(it, null, Modifier.size(14.dp), tint = fg) }
        }
    }
}

private data class Preset(val label: String, val celsius: Int)

private val NOZZLE_PRESETS = listOf(Preset("PLA", 210), Preset("PETG", 240), Preset("ABS", 260))
private val BED_PRESETS = listOf(Preset("PLA", 60), Preset("PETG", 80), Preset("ABS", 100))

/** Nozzle and bed: − / + by 5°, a typed value, or a material preset. */
@Composable
fun TemperatureCards(p: PrinterStatus, controls: Set<Control>, commands: CommandRunner) {
    val online = p.state != PrinterState.OFFLINE
    if (p.nozzle != null || Control.NOZZLE_TEMP in controls) TempCard(
        "Nozzle", p.nozzle, 320, NOZZLE_PRESETS, enabled = Control.NOZZLE_TEMP in controls && online && !commands.busy,
    ) { celsius, onRefused -> commands.run(PrinterCommand.SetNozzle(celsius), onRefused) }
    if (p.bed != null || Control.BED_TEMP in controls) TempCard(
        "Bed", p.bed, 120, BED_PRESETS, enabled = Control.BED_TEMP in controls && online && !commands.busy,
    ) { celsius, onRefused -> commands.run(PrinterCommand.SetBed(celsius), onRefused) }
    p.chamber?.let { c ->
        Panel(Modifier.fillMaxWidth().padding(bottom = 10.dp)) {
            Row(Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically) {
                Text("Chamber", Modifier.weight(1f), style = MaterialTheme.typography.titleSmall)
                Text(formatTemp(c), style = MaterialTheme.typography.titleMedium.merge(NumberStyle))
            }
        }
    }
}

/** How long a target just set is shown while the printer still reports the old one. */
private const val PENDING_TARGET_MS = 15_000L

@Composable
private fun TempCard(
    label: String,
    t: Temperature?,
    max: Int,
    presets: List<Preset>,
    enabled: Boolean,
    /** Sends a target and returns whether it was sent; the second argument is called if it is refused. */
    send: (Int, () -> Unit) -> Boolean,
) {
    val studio = LocalStudio.current
    val reported = t?.target?.roundToInt() ?: 0
    // The target just sent, until the printer reports it: the next tap goes on from there.
    var pending by remember(reported) { mutableStateOf<Int?>(null) }
    val target = pending ?: reported
    // [enabled] comes back when the command is through, so the time counts from then.
    LaunchedEffect(pending, enabled) {
        if (pending != null) {
            delay(PENDING_TARGET_MS)
            pending = null
        }
    }
    fun onSet(celsius: Int) {
        if (send(celsius) { pending = null }) pending = celsius
    }
    var text by remember(target) { mutableStateOf(target.toString()) }
    val focus = LocalFocusManager.current
    fun commit() {
        val v = text.toIntOrNull()?.coerceIn(0, max)
        if (v != null && v != target) onSet(v) else text = target.toString()
        focus.clearFocus()
    }
    Panel(Modifier.fillMaxWidth().padding(bottom = 10.dp)) {
        Column(Modifier.padding(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(label, style = MaterialTheme.typography.titleSmall)
                    Text("Now ${t?.current?.roundToInt()?.let { "$it°" } ?: "–"}", style = MaterialTheme.typography.bodySmall, color = studio.muted)
                }
                RoundIcon(Icons.Filled.Remove, "Lower $label target", enabled && target > 0) { onSet((target - 5).coerceAtLeast(0)) }
                // The number is a text field: tap it to type a value; the underline says so.
                Column(Modifier.width(84.dp).padding(horizontal = 6.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        BasicTextField(
                            value = text,
                            onValueChange = { new -> text = new.filter { it.isDigit() }.take(3) },
                            enabled = enabled,
                            singleLine = true,
                            textStyle = TextStyle(
                                color = if (enabled) MaterialTheme.colorScheme.onSurface else studio.muted,
                                fontSize = 22.sp, textAlign = TextAlign.Center,
                            ).merge(NumberStyle),
                            cursorBrush = SolidColor(MaterialTheme.colorScheme.onSurface),
                            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number, imeAction = ImeAction.Done),
                            keyboardActions = KeyboardActions(onDone = { commit() }),
                            // Only as wide as the digits, so the degree sign sits right after them.
                            modifier = Modifier.width(IntrinsicSize.Min).widthIn(min = 14.dp)
                                .onFocusChanged { if (!it.isFocused && text != target.toString()) commit() },
                        )
                        Text("°", fontSize = 22.sp, color = studio.muted)
                    }
                    Box(Modifier.fillMaxWidth().height(2.dp).background(studio.muted.copy(alpha = 0.6f)))
                }
                RoundIcon(Icons.Filled.Add, "Raise $label target", enabled && target < max) { onSet((target + 5).coerceAtMost(max)) }
            }
            Spacer(Modifier.height(12.dp))
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                presets.forEach { pr ->
                    Chip(pr.label, sub = "${pr.celsius}°", selected = target == pr.celsius, enabled = enabled, modifier = Modifier.weight(1f)) { onSet(pr.celsius) }
                }
                Chip("Off", selected = target == 0, enabled = enabled, modifier = Modifier.weight(1f)) { onSet(0) }
            }
        }
    }
}

@Composable
fun RoundIcon(icon: ImageVector, description: String, enabled: Boolean, onClick: () -> Unit) {
    val studio = LocalStudio.current
    Box(
        Modifier.size(44.dp).clip(CircleShape).background(MaterialTheme.colorScheme.surfaceContainerHigh)
            .clickable(enabled = enabled, role = Role.Button, onClickLabel = description, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Icon(icon, description, Modifier.size(20.dp), tint = if (enabled) MaterialTheme.colorScheme.onSurface else studio.muted.copy(alpha = 0.5f))
    }
}

@Composable
fun Chip(text: String, selected: Boolean, enabled: Boolean = true, modifier: Modifier = Modifier, sub: String? = null, onClick: () -> Unit) {
    val studio = LocalStudio.current
    val shape = RoundedCornerShape(50)
    val color = when {
        selected -> MaterialTheme.colorScheme.onPrimary
        enabled -> MaterialTheme.colorScheme.onSurface
        else -> studio.muted
    }
    Box(
        modifier.heightIn(min = if (sub != null) 48.dp else 40.dp).clip(shape)
            .background(if (selected) MaterialTheme.colorScheme.primary else Color.Transparent)
            .border(1.dp, if (selected) Color.Transparent else studio.hairline, shape)
            .clickable(enabled = enabled, role = Role.Button, onClick = onClick)
            .padding(horizontal = 6.dp),
        contentAlignment = Alignment.Center,
    ) {
        Column(horizontalAlignment = Alignment.CenterHorizontally) {
            Text(text, style = MaterialTheme.typography.labelMedium, maxLines = 1, softWrap = false, textAlign = TextAlign.Center, color = color)
            // A second, smaller line (e.g. a preset's temperature) so narrow chips never drop it.
            if (sub != null) Text(sub, style = MaterialTheme.typography.labelSmall, maxLines = 1, softWrap = false, color = color.copy(alpha = 0.75f))
        }
    }
}

/** Below this many degrees most printers refuse to extrude; the app warns but still sends. */
private const val COLD_EXTRUDE = 170

/**
 * Moving the head and the extruder, for an idle printer. The printer may not know where its
 * axes are (after power-on or motors off), so homing comes first in the card.
 */
@Composable
fun MoveCard(p: PrinterStatus, controls: Set<Control>, commands: CommandRunner) {
    if (Control.MOVE !in controls) return
    val studio = LocalStudio.current
    if (!p.state.ready) {
        Panel(Modifier.fillMaxWidth().padding(bottom = 10.dp)) {
            Row(Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically) {
                Icon(Icons.Outlined.Info, null, Modifier.size(18.dp), tint = studio.muted)
                Spacer(Modifier.width(10.dp))
                Text("Move is available when the printer is idle", style = MaterialTheme.typography.bodyMedium, color = studio.muted)
            }
        }
        return
    }
    var step by remember { mutableDoubleStateOf(10.0) }
    var confirmMotors by remember { mutableStateOf(false) }
    val can = !commands.busy
    Panel(Modifier.fillMaxWidth().padding(bottom = 10.dp)) {
        Column(Modifier.padding(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Move", style = MaterialTheme.typography.titleSmall)
                if (Control.MOTORS_OFF in controls) IconButton(onClick = { confirmMotors = true }, enabled = can) {
                    Icon(Icons.Outlined.LockOpen, "Unlock motors", Modifier.size(18.dp), tint = studio.muted)
                }
                Spacer(Modifier.weight(1f))
                listOf(0.1, 1.0, 10.0, 50.0).forEach { s ->
                    Chip(if (s < 1) "$s" else "${s.toInt()}", selected = step == s, modifier = Modifier.padding(start = 6.dp)) { step = s }
                }
                Text(" mm", style = MaterialTheme.typography.labelMedium, color = studio.muted)
            }
            Row(
                Modifier.fillMaxWidth().padding(vertical = 10.dp).clip(RoundedCornerShape(12.dp)).background(studio.warn.copy(alpha = 0.12f)).padding(10.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Icon(Icons.Outlined.WarningAmber, null, Modifier.size(18.dp), tint = studio.warn)
                Spacer(Modifier.width(8.dp))
                Text(
                    "Home first if the printer was just switched on or its motors were unlocked, so it knows where the head is.",
                    style = MaterialTheme.typography.bodySmall,
                )
            }
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp), verticalAlignment = Alignment.CenterVertically) {
                // X/Y pad with Home in the middle.
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    RoundIcon(Icons.Filled.KeyboardArrowUp, "Y plus", can) { commands.run(PrinterCommand.Move('y', step)) }
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        RoundIcon(Icons.Filled.KeyboardArrowLeft, "X minus", can) { commands.run(PrinterCommand.Move('x', -step)) }
                        Spacer(Modifier.width(6.dp))
                        RoundIcon(Icons.Outlined.Home, "Home all axes", can) { commands.run(PrinterCommand.Home) }
                        Spacer(Modifier.width(6.dp))
                        RoundIcon(Icons.Filled.KeyboardArrowRight, "X plus", can) { commands.run(PrinterCommand.Move('x', step)) }
                    }
                    RoundIcon(Icons.Filled.KeyboardArrowDown, "Y minus", can) { commands.run(PrinterCommand.Move('y', -step)) }
                }
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    WideButton("Z up", can) { commands.run(PrinterCommand.Move('z', step)) }
                    WideButton("Z down", can) { commands.run(PrinterCommand.Move('z', -step)) }
                    WideButton("Home all", can) { commands.run(PrinterCommand.Home) }
                }
            }
        }
    }
    if (Control.EXTRUDE in controls) ExtruderCard(p, commands)
    if (confirmMotors) AlertDialog(
        onDismissRequest = { confirmMotors = false },
        title = { Text("Unlock the motors?") },
        text = { Text("You can then move the head and bed by hand. Home the printer before moving it from the app again.") },
        confirmButton = { TextButton(onClick = { confirmMotors = false; commands.run(PrinterCommand.MotorsOff) }) { Text("Unlock") } },
        dismissButton = { TextButton(onClick = { confirmMotors = false }) { Text("Cancel") } },
    )
}

@Composable
private fun ExtruderCard(p: PrinterStatus, commands: CommandRunner) {
    val studio = LocalStudio.current
    var length by remember { mutableDoubleStateOf(10.0) }
    val nozzle = p.nozzle?.current
    val cold = nozzle != null && nozzle < COLD_EXTRUDE
    Panel(Modifier.fillMaxWidth().padding(bottom = 10.dp)) {
        Column(Modifier.padding(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Extruder", Modifier.weight(1f), style = MaterialTheme.typography.titleSmall)
                listOf(5.0, 10.0, 50.0).forEach { s ->
                    Chip("${s.toInt()}", selected = length == s, modifier = Modifier.padding(start = 6.dp)) { length = s }
                }
                Text(" mm", style = MaterialTheme.typography.labelMedium, color = studio.muted)
            }
            if (cold) Row(Modifier.padding(top = 10.dp), verticalAlignment = Alignment.CenterVertically) {
                Icon(Icons.Outlined.WarningAmber, null, Modifier.size(18.dp), tint = studio.warn)
                Spacer(Modifier.width(8.dp))
                Text(
                    "The nozzle is ${nozzle?.roundToInt()}°. Fine for cold pulls and maintenance, but some printers refuse to extrude below $COLD_EXTRUDE°.",
                    style = MaterialTheme.typography.bodySmall,
                )
            }
            Row(Modifier.padding(top = 10.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Box(Modifier.weight(1f)) { WideButton("Extrude", !commands.busy) { commands.run(PrinterCommand.Extrude(length)) } }
                Box(Modifier.weight(1f)) { WideButton("Retract", !commands.busy) { commands.run(PrinterCommand.Extrude(-length)) } }
            }
        }
    }
}

@Composable
private fun WideButton(text: String, enabled: Boolean, onClick: () -> Unit) {
    val studio = LocalStudio.current
    val shape = RoundedCornerShape(50)
    Box(
        Modifier.fillMaxWidth().heightIn(min = 44.dp).clip(shape).border(1.dp, studio.hairline, shape)
            .clickable(enabled = enabled, role = Role.Button, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Text(text, style = MaterialTheme.typography.labelLarge, color = if (enabled) MaterialTheme.colorScheme.onSurface else studio.muted)
    }
}
