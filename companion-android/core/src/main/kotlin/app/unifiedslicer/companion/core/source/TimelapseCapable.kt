package app.unifiedslicer.companion.core.source

import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.BambuAccount
import app.unifiedslicer.companion.core.model.LanKind
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.Timelapse
import java.io.File

/** A source whose printers keep timelapse videos the app can copy. */
interface TimelapseCapable {
    /** Newest first. Throws with a readable message when the printer can't be reached. */
    suspend fun timelapses(deviceId: String): List<Timelapse>

    /** Copies [video] to [target], first having the printer make it when it only has the pictures. */
    suspend fun downloadTimelapse(deviceId: String, video: Timelapse, target: File, progress: SendProgress)
}

/**
 * Whether this app can read the timelapses of [account]'s printers. Elegoo and Creality offer none
 * through their clouds: Elegoo's own slicer and wiki leave timelapses out while the printer is
 * connected to its cloud.
 */
fun hasTimelapses(account: Account): Boolean =
    account is BambuAccount ||
        account is LanPrinter && account.kind in setOf(LanKind.BAMBU, LanKind.ELEGOO_CC2, LanKind.MOONRAKER, LanKind.OCTOPRINT)
