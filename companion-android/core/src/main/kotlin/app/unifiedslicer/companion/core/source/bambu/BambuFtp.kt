package app.unifiedslicer.companion.core.source.bambu

import app.unifiedslicer.companion.core.model.Timelapse
import app.unifiedslicer.companion.core.net.AuthException
import app.unifiedslicer.companion.core.net.bambuPrinterSocketFactory
import app.unifiedslicer.companion.core.net.certificateProblem
import app.unifiedslicer.companion.core.net.copyTo
import app.unifiedslicer.companion.core.source.SendProgress
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.Closeable
import java.io.File
import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket
import java.time.LocalDateTime
import java.time.ZoneId
import javax.net.ssl.SSLSocket
import javax.net.ssl.SSLSocketFactory

/**
 * Timelapses in a Bambu printer's storage, read over its own file service: FTP over TLS on port
 * 990, user "bblp", password = the access code. The printer answers it in cloud mode too, but only
 * to devices that reach it directly.
 */
class BambuTimelapses(
    private val host: String,
    private val accessCode: String,
    serial: String,
    private val port: Int = 990,
    /** A new one for each login, so that its connections only find its own TLS session to resume. */
    private val sockets: () -> SSLSocketFactory = { bambuPrinterSocketFactory(serial) },
) {
    suspend fun list(): List<Timelapse> = session { ftp -> parseListing(ftp.list(FOLDER)) }

    suspend fun download(video: Timelapse, target: File, progress: SendProgress) = session { ftp ->
        progress.update(0, "Copying the video…")
        val size = video.sizeBytes?.takeIf { it > 0 }
        val copied = ftp.retrieve("$FOLDER/${video.id}") { input ->
            target.outputStream().use { out -> input.copyTo(out) { done -> size?.let { progress.update((done * 100 / it).toInt().coerceAtMost(100), null) } } }
        }
        if (size != null && copied < size) throw IOException("The connection to the printer was lost. Try again.")
    }

    private suspend fun <T> session(block: suspend (Ftps) -> T): T = withContext(Dispatchers.IO) {
        val ftp = try {
            Ftps(host, port, sockets())
        } catch (e: IOException) {
            throw IOException(certificateProblem(e) ?: UNREACHABLE, e)
        }
        ftp.use {
            it.login("bblp", accessCode)
            block(it)
        }
    }

    companion object {
        private const val FOLDER = "/timelapse"
        const val UNREACHABLE = "Couldn't reach the printer. Bambu's cloud doesn't give this app timelapses, so the phone copies them " +
            "straight from the printer: connect to the printer's Wi-Fi or a VPN to it. The printer can stay in cloud mode."

        private val ENTRY = Regex("""^-\S*\s+\d+\s+\S+\s+\S+\s+(\d+)\s+\S+\s+\S+\s+\S+\s(.+)$""")
        private val STAMP = Regex("""(\d{4})-(\d\d)-(\d\d)_(\d\d)-(\d\d)-(\d\d)""")

        /** The videos in a Unix-style listing, newest first; they are named video_2026-12-01_18-30-05.mp4 (or .avi). */
        fun parseListing(lines: List<String>): List<Timelapse> = lines.mapNotNull { line ->
            val (size, name) = ENTRY.find(line)?.destructured ?: return@mapNotNull null
            if ('/' in name || !name.endsWith(".mp4", ignoreCase = true) && !name.endsWith(".avi", ignoreCase = true)) return@mapNotNull null
            val at = STAMP.find(name)?.destructured?.let { (y, mo, d, h, mi, s) ->
                runCatching { LocalDateTime.of(y.toInt(), mo.toInt(), d.toInt(), h.toInt(), mi.toInt(), s.toInt()) }.getOrNull()
            }
            Timelapse(id = name, fileName = name, sizeBytes = size.toLong(), recordedAt = at?.atZone(ZoneId.systemDefault())?.toInstant()?.toEpochMilli())
        }.sortedByDescending { it.recordedAt ?: 0 }
    }
}

/** The little of FTP over implicit TLS that reading a folder and a file takes (passive mode, binary). */
private class Ftps(private val host: String, private val port: Int, private val sockets: SSLSocketFactory) : Closeable {
    private val control = open(port)
    private val input = control.inputStream.bufferedReader()

    init {
        try {
            expect(reply(), 220)
        } catch (e: IOException) {
            close()
            throw e
        }
    }

    fun login(user: String, password: String) {
        send("USER $user")
        val asked = reply()
        if (code(asked) != 230) {
            expect(asked, 331)
            send("PASS $password")
            if (code(reply()) != 230) throw AuthException("The printer rejected the access code")
        }
        command("PBSZ 0", 200)
        command("PROT P", 200)
        command("TYPE I", 200)
    }

    /** The lines of [folder]'s listing; empty when the printer has no such folder. */
    suspend fun list(folder: String): List<String> {
        send("CWD $folder")
        if (code(reply()) == 550) return emptyList()
        return transfer("LIST") { it.bufferedReader().readLines() }
    }

    suspend fun <T> retrieve(path: String, read: suspend (java.io.InputStream) -> T): T = transfer("RETR $path", read)

    private suspend fun <T> transfer(command: String, read: suspend (java.io.InputStream) -> T): T {
        send("PASV")
        val numbers = Regex("""(\d+),(\d+),(\d+),(\d+),(\d+),(\d+)""").find(expect(reply(), 227))?.groupValues
            ?: throw IOException("Unexpected answer from the printer")
        // Always the host we know: the printer may name an address this phone can't use.
        val plain = connect(numbers[5].toInt() * 256 + numbers[6].toInt())
        try {
            send(command)
            val started = reply()
            if (code(started) == 550) throw IOException("The video is no longer on the printer")
            if (code(started) != 150 && code(started) != 125) throw IOException("The printer refused the request ($started)")
            val result = secure(plain).inputStream.use { read(it) }
            confirm()
            return result
        } finally {
            plain.close()
        }
    }

    /** Without this, a transfer the printer refused would look like an empty one. */
    private fun confirm() {
        control.soTimeout = 5_000
        val end = try {
            reply()
        } catch (e: IOException) {
            return // some firmware leaves the closing 226 out
        } finally {
            control.soTimeout = 20_000
        }
        if ((code(end) ?: 0) >= 400) throw IOException("The printer broke off the transfer ($end)")
    }

    private fun connect(port: Int) = ControlPortSocket().apply {
        try {
            connect(InetSocketAddress(host, port), 6_000)
            soTimeout = 20_000
        } catch (e: IOException) {
            close()
            throw e
        }
    }

    private fun open(port: Int): SSLSocket {
        val plain = connect(port)
        return try {
            secure(plain)
        } catch (e: IOException) {
            plain.close()
            throw e
        }
    }

    /**
     * The X1's server only accepts a data connection that resumes the control connection's TLS
     * session. TLS libraries look sessions up by host and port, and take the port from the socket,
     * so data connections give the control port as theirs.
     */
    private inner class ControlPortSocket : Socket() {
        override fun getPort() = this@Ftps.port
    }

    /** TLS 1.2, because a 1.3 session can't be relied on to be resumable more than once. */
    private fun secure(plain: Socket): SSLSocket =
        (sockets.createSocket(plain, host, port, true) as SSLSocket).apply {
            enabledProtocols = arrayOf("TLSv1.2")
            startHandshake()
        }

    private fun command(line: String, expected: Int) {
        send(line)
        expect(reply(), expected)
    }

    private fun send(line: String) = control.outputStream.run { write("$line\r\n".toByteArray()); flush() }

    /** The last line of the next reply; "123-" starts one of several lines. */
    private fun reply(): String {
        var line = input.readLine() ?: throw IOException("The printer closed the connection")
        if (line.length > 3 && line[3] == '-') {
            val end = line.take(3) + " "
            do line = input.readLine() ?: throw IOException("The printer closed the connection") while (!line.startsWith(end))
        }
        return line
    }

    private fun code(reply: String) = reply.take(3).toIntOrNull()

    private fun expect(reply: String, expected: Int): String =
        if (code(reply) == expected) reply else throw IOException("Unexpected answer from the printer ($reply)")

    override fun close() = control.close()
}
