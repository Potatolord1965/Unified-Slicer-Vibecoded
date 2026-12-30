package app.unifiedslicer.companion.core

import java.io.File
import java.net.InetAddress
import java.security.KeyStore
import java.util.concurrent.CopyOnWriteArrayList
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLServerSocket
import javax.net.ssl.SSLSocket
import javax.net.ssl.SSLSocketFactory
import javax.net.ssl.TrustManagerFactory
import kotlin.concurrent.thread

/** Just enough FTP over implicit TLS to stand in for a Bambu printer's storage. */
class FakeFtps(dir: File, private val password: String, private val listing: List<String>, private val files: Map<String, ByteArray>) : AutoCloseable {
    private val newContext: () -> SSLContext = run {
        val store = File(dir, "ftps.p12")
        ProcessBuilder(
            File(System.getProperty("java.home"), "bin/keytool").path, "-genkeypair", "-alias", "p", "-keyalg", "RSA", "-dname", "CN=S1",
            "-storetype", "PKCS12", "-keystore", store.path, "-storepass", "secret",
        ).redirectErrorStream(true).start().apply { inputStream.readBytes(); check(waitFor() == 0) }
        val keys = KeyStore.getInstance("PKCS12").apply { store.inputStream().use { load(it, "secret".toCharArray()) } }
        val km = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm()).apply { init(keys, "secret".toCharArray()) }
        // The certificate is its own issuer, so it is also what the client trusts.
        val trusted = KeyStore.getInstance("PKCS12").apply { load(null, null); setCertificateEntry("p", keys.getCertificate("p")) }
        val tm = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm()).apply { init(trusted) }
        val create = { SSLContext.getInstance("TLS").apply { init(km.keyManagers, tm.trustManagers, null) } }
        create
    }
    private val tls = newContext()
    private val server = listen()
    val port: Int = server.localPort
    val clientSockets: () -> SSLSocketFactory = { newContext().socketFactory }
    val commands = CopyOnWriteArrayList<String>()
    /** Ends a file transfer after this many bytes. */
    @Volatile var cutAfter: Int? = null

    private fun listen() = tls.serverSocketFactory.createServerSocket(0, 10, InetAddress.getByName("127.0.0.1")) as SSLServerSocket

    init {
        thread(isDaemon = true) { runCatching { while (true) server.accept().let { s -> thread(isDaemon = true) { runCatching { (s as SSLSocket).use(::serve) } } } } }
    }

    private fun serve(s: SSLSocket) {
        val out = s.getOutputStream()
        fun say(line: String) { out.write("$line\r\n".toByteArray()); out.flush() }
        var data: SSLServerSocket? = null
        fun send(bytes: ByteArray) {
            say("150 Here it comes")
            val reused = data!!.use { d ->
                (d.accept() as SSLSocket).use {
                    // As the X1's server does it: only for a connection that resumes the first one's session.
                    val same = it.session.creationTime == s.session.creationTime && it.session.id.contentEquals(s.session.id)
                    if (same) it.outputStream.write(bytes)
                    same
                }
            }
            say(if (reused) "226 Done" else "522 SSL connection failed: session reuse required")
        }
        say("220-Welcome\r\n220 Ready")
        s.getInputStream().bufferedReader().forEachLine { line ->
            commands += line
            val arg = line.substringAfter(' ', "")
            when (line.substringBefore(' ')) {
                "USER" -> say("331 Password?")
                "PASS" -> say(if (arg == password) "230 OK" else "530 No")
                "CWD" -> say(if (arg == "/timelapse") "250 OK" else "550 No such folder")
                "PASV" -> {
                    data = listen()
                    // An address the client must not use.
                    say("227 Entering Passive Mode (10,255,255,1,${data!!.localPort / 256},${data!!.localPort % 256})")
                }
                "LIST" -> send(listing.joinToString("\r\n", postfix = "\r\n").toByteArray())
                "RETR" -> files[arg]?.let { f -> send(cutAfter?.let { f.copyOf(it) } ?: f) } ?: say("550 No such file")
                else -> say("200 OK")
            }
        }
    }

    override fun close() = server.close()
}
