package app.unifiedslicer.companion.core.source

import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.BambuAccount
import app.unifiedslicer.companion.core.model.CrealityAccount
import app.unifiedslicer.companion.core.model.ElegooAccount
import app.unifiedslicer.companion.core.model.LanKind
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.MarkforgedAccount
import app.unifiedslicer.companion.core.model.PrinterState

/** What a printer can be told to do from the app. */
enum class Control { PAUSE, RESUME, STOP, NOZZLE_TEMP, BED_TEMP, LIGHT, SPEED, MOVE,
    /** Push filament out of the nozzle or pull it back. */
    EXTRUDE,
    /** Switch the stepper motors off, so the head can be moved by hand. */
    MOTORS_OFF,
}

/** Bambu's print speed levels; [level] is the value the printer reports and accepts. */
enum class SpeedLevel(val level: Int, val label: String) {
    SILENT(1, "Silent"), STANDARD(2, "Standard"), SPORT(3, "Sport"), LUDICROUS(4, "Ludicrous");

    companion object {
        fun of(level: Int?) = entries.firstOrNull { it.level == level }
    }
}

sealed interface PrinterCommand {
    val control: Control

    data object Pause : PrinterCommand { override val control get() = Control.PAUSE }
    data object Resume : PrinterCommand { override val control get() = Control.RESUME }
    data object Stop : PrinterCommand { override val control get() = Control.STOP }
    /** 0 turns the heater off. */
    data class SetNozzle(val celsius: Int) : PrinterCommand { override val control get() = Control.NOZZLE_TEMP }
    data class SetBed(val celsius: Int) : PrinterCommand { override val control get() = Control.BED_TEMP }
    data class Light(val on: Boolean) : PrinterCommand { override val control get() = Control.LIGHT }
    data class Speed(val level: SpeedLevel) : PrinterCommand { override val control get() = Control.SPEED }
    /** Homes all axes. */
    data object Home : PrinterCommand { override val control get() = Control.MOVE }
    /** Moves one axis ('x', 'y' or 'z') by [mm], relative to where it is. */
    data class Move(val axis: Char, val mm: Double) : PrinterCommand {
        init { require(axis in "xyz") { "axis must be x, y or z" } }
        override val control get() = Control.MOVE
    }
    /**
     * Pushes [mm] of filament through the nozzle; negative retracts. Sent even when the nozzle is
     * cold, for maintenance: printers with cold-extrusion protection refuse it themselves.
     */
    data class Extrude(val mm: Double) : PrinterCommand {
        init { require(mm != 0.0 && kotlin.math.abs(mm) <= 100) { "extrude between -100 and 100 mm" } }
        override val control get() = Control.EXTRUDE
    }
    /** Switches the stepper motors off; the printer then needs homing before it moves again. */
    data object MotorsOff : PrinterCommand { override val control get() = Control.MOTORS_OFF }
}

/** What a Pause or Resume pressed outside the app has to do, given what the printer reports now. */
enum class LateCommand { SEND, ALREADY_DONE, TOO_LATE }

/** The notification's button may be older than [state], so the command is only sent where it still fits. */
fun lateCommand(state: PrinterState, command: PrinterCommand): LateCommand = when {
    command == PrinterCommand.Pause && state == PrinterState.PRINTING -> LateCommand.SEND
    command == PrinterCommand.Pause && state == PrinterState.PAUSED -> LateCommand.ALREADY_DONE
    command == PrinterCommand.Resume && state == PrinterState.PAUSED -> LateCommand.SEND
    command == PrinterCommand.Resume && state == PrinterState.PRINTING -> LateCommand.ALREADY_DONE
    else -> LateCommand.TOO_LATE
}

/** A source whose printers take commands. */
interface Controllable {
    /** Sends [command] to the printer [deviceId]. Throws with a readable message when it is refused. */
    suspend fun control(deviceId: String, command: PrinterCommand)
}

private val JOB = setOf(Control.PAUSE, Control.RESUME, Control.STOP)
private val JOB_AND_TEMPS = JOB + Control.NOZZLE_TEMP + Control.BED_TEMP
private val FULL = JOB_AND_TEMPS + Control.MOVE
// Printers that take raw G-code also take extrude and motors-off.
private val GCODE = FULL + Control.EXTRUDE + Control.MOTORS_OFF

/** The controls printers of [account] offer in this app. */
fun controlsFor(account: Account): Set<Control> = when (account) {
    is BambuAccount -> GCODE + Control.LIGHT + Control.SPEED
    is ElegooAccount -> FULL
    is CrealityAccount -> GCODE + Control.LIGHT
    is MarkforgedAccount -> emptySet()
    is LanPrinter -> when (account.kind) {
        LanKind.BAMBU -> GCODE + Control.LIGHT + Control.SPEED
        LanKind.MOONRAKER, LanKind.OCTOPRINT -> GCODE
        LanKind.ELEGOO_CC2 -> FULL
        LanKind.PRUSALINK, LanKind.ELEGOO_SDCP -> JOB
    }
}

/**
 * Whether objects of the running print can be skipped in Bambu Handy. Newer Bambu firmware only takes
 * cloud commands from Bambu's own apps, so this app opens Handy instead of sending "skip_objects".
 */
fun skipsInBambuHandy(account: Account, state: PrinterState): Boolean =
    account is BambuAccount && (state == PrinterState.PRINTING || state == PrinterState.PAUSED)

/** G-code for a move, home, extrude or motors-off, for printers that take raw G-code. Null for other commands. */
fun motionGcode(command: PrinterCommand): String? = when (command) {
    PrinterCommand.Home -> "G28"
    // Relative move at a modest feed rate, then back to absolute; Z moves slower.
    is PrinterCommand.Move -> {
        val feed = if (command.axis == 'z') 600 else 3000
        "G91\nG1 ${command.axis.uppercaseChar()}${fmt(command.mm)} F$feed\nG90"
    }
    // Relative extruder only for this move, at 5 mm/s, then back to absolute.
    is PrinterCommand.Extrude -> "M83\nG1 E${fmt(command.mm)} F300\nM82"
    PrinterCommand.MotorsOff -> "M18"
    else -> null
}

private fun fmt(mm: Double) = if (mm == mm.toLong().toDouble()) mm.toLong().toString() else mm.toString()

/** A source whose printers keep files that can be listed and printed again. */
interface FileBrowsable {
    suspend fun files(deviceId: String): List<app.unifiedslicer.companion.core.model.PrinterFile>
    /** Starts printing [file], already on the printer. */
    suspend fun printFile(deviceId: String, file: app.unifiedslicer.companion.core.model.PrinterFile)
}

/** A source that keeps a history of past prints. */
interface HistoryCapable {
    /** Newest first. */
    suspend fun history(deviceId: String): List<app.unifiedslicer.companion.core.model.PastPrint>
}

/** A source that can start a past print again from the file the printer still has. */
interface ReprintCapable {
    /** Checks that the printer is free and still has the file of [job]. Throws with a readable message when not. */
    suspend fun reprint(deviceId: String, job: app.unifiedslicer.companion.core.model.PastPrint): app.unifiedslicer.companion.core.model.Reprint
    /** Starts [print]. Throws with a readable message when it is refused. */
    suspend fun printAgain(deviceId: String, print: app.unifiedslicer.companion.core.model.Reprint, choice: app.unifiedslicer.companion.core.model.ReprintChoice)
}

/** Throws unless a printer in [state] takes a new print. */
internal fun requireReady(state: app.unifiedslicer.companion.core.model.PrinterState) {
    if (state.ready) return
    throw java.io.IOException(when {
        state.active -> "The printer is busy with another print."
        state == app.unifiedslicer.companion.core.model.PrinterState.OFFLINE -> "The printer is offline."
        else -> "The printer's state isn't known yet, so it might be printing."
    })
}

/** Whether printers of [account] can list their stored files in this app. */
fun canBrowseFiles(account: Account): Boolean =
    account is LanPrinter && account.kind in setOf(LanKind.MOONRAKER, LanKind.OCTOPRINT, LanKind.PRUSALINK)

/** Whether this app can read [account]'s print history. */
fun hasHistory(account: Account): Boolean =
    account is BambuAccount || account is ElegooAccount ||
        account is LanPrinter && (account.kind == LanKind.MOONRAKER || account.kind == LanKind.ELEGOO_CC2)
