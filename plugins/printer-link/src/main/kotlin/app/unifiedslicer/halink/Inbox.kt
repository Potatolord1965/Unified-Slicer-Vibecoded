package app.unifiedslicer.halink

import app.unifiedslicer.companion.core.handoff.SignInCode
import app.unifiedslicer.companion.core.handoff.SignInHandoff
import app.unifiedslicer.companion.core.handoff.mergeAccounts
import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.LanKind
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.net.str
import com.google.zxing.BarcodeFormat
import com.google.zxing.BinaryBitmap
import com.google.zxing.DecodeHintType
import com.google.zxing.RGBLuminanceSource
import com.google.zxing.ReaderException
import com.google.zxing.common.HybridBinarizer
import com.google.zxing.qrcode.QRCodeReader
import java.awt.image.BufferedImage
import java.io.IOException
import java.nio.file.Files
import java.nio.file.Path
import javax.imageio.ImageIO
import kotlin.io.path.exists
import kotlin.io.path.inputStream
import kotlin.io.path.readText

/** The text of the QR code in a picture, or null. */
fun readQr(image: BufferedImage): String? {
    val w = image.width
    val h = image.height
    val source = RGBLuminanceSource(w, h, image.getRGB(0, 0, w, h, null, 0, w))
    val hints = mapOf(DecodeHintType.TRY_HARDER to true, DecodeHintType.POSSIBLE_FORMATS to listOf(BarcodeFormat.QR_CODE))
    return listOf(source, source.invert()).firstNotNullOfOrNull {
        try {
            QRCodeReader().decode(BinaryBitmap(HybridBinarizer(it)), hints).text
        } catch (_: ReaderException) {
            null
        }
    }
}

/**
 * Setup without opening a port: whoever can write to [dir] (the machine's own user, over SSH) drops
 * `signin.png`, a picture of the slicer's account QR code, or `printer.json`, one printer's address.
 * Files are deleted as soon as they are read, because both hold secrets.
 */
class Inbox(private val dir: Path, private val accounts: AccountFile, private val handoff: SignInHandoff) {
    /** Handles what is waiting. Returns what to tell the person, or null when there was nothing. */
    suspend fun poll(): String? = try {
        take("signin.png") { p -> p.inputStream().use { ImageIO.read(it) } }?.let { signIn(it.getOrNull()) }
            ?: take("printer.json") { it.readText() }?.let { addPrinter(it.getOrNull().orEmpty()) }
    } catch (e: IOException) {
        "Failed: ${e.message}"
    }

    private fun <T> take(name: String, read: (Path) -> T?): Result<T?>? {
        val f = dir.resolve(name)
        // Not a link: the folder is writable by another user.
        if (!f.exists() || Files.isSymbolicLink(f) || !Files.isRegularFile(f)) return null
        return runCatching { read(f) }.also { Files.deleteIfExists(f) }
    }

    private suspend fun signIn(image: BufferedImage?): String {
        val text = image?.let(::readQr) ?: return "Failed: no QR code in that picture. Snip the whole code and try again."
        val code = SignInCode.parse(text) ?: return "Failed: that isn't Unified Slicer's account code."
        val got = handoff.fetch(code).accounts
        if (got.isEmpty()) return "Failed: Unified Slicer isn't signed in to any printer service."
        accounts.change { saved ->
            val merged = mergeAccounts(saved, got)
            val ids = merged.map { it.id }.toSet()
            saved.filter { it.id !in ids } + merged
        }
        return "Signed in: " + joinNames(got.map { it.kindLabel })
    }

    private fun addPrinter(text: String): String {
        val j = parseJson(text)
        val kind = LanKind.entries.firstOrNull { it.name == j.str("kind") } ?: return "Failed: unknown kind of printer."
        val host = j.str("host")?.trim()?.takeIf { it.matches(Regex("""[A-Za-z0-9.:\-]+""")) } ?: return "Failed: that isn't a printer address."
        val printer = LanPrinter("lan-${kind.name.lowercase()}-$host", j.str("name") ?: kind.label, kind, host, j.str("secret").orEmpty())
        accounts.change { saved: List<Account> -> saved.filter { it.id != printer.id } + printer }
        return "Added ${printer.label} at $host"
    }
}
