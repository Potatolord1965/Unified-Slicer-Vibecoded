package app.unifiedslicer.companion.core

import okhttp3.Interceptor
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Protocol
import okhttp3.Request
import okhttp3.Response
import okhttp3.ResponseBody.Companion.toResponseBody
import java.io.DataInputStream
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.CopyOnWriteArrayList
import kotlin.concurrent.thread

/** A client that never leaves the process: [answer] gives the HTTP status and body for each request. */
fun fakeHttp(answer: (Request) -> Pair<Int, String>): OkHttpClient = OkHttpClient.Builder().addInterceptor(Interceptor { chain ->
    val (code, body) = answer(chain.request())
    Response.Builder().request(chain.request()).protocol(Protocol.HTTP_1_1).code(code).message("fake")
        .body(body.toResponseBody("application/json".toMediaType())).build()
}).build()

/** Just enough of an MQTT 3.1.1 broker (QoS 0) to stand in for a printer or its cloud. */
class FakeBroker(port: Int = 0, private val onPublish: FakeBroker.(topic: String, payload: String) -> Unit) : AutoCloseable {
    private val server = ServerSocket(port, 50, InetAddress.getByName("127.0.0.1"))
    private val clients = CopyOnWriteArrayList<Socket>()
    val uri = "tcp://127.0.0.1:${server.localPort}"
    val received = CopyOnWriteArrayList<Pair<String, String>>()

    init {
        thread(isDaemon = true) {
            runCatching {
                while (true) {
                    val s = server.accept()
                    clients += s
                    thread(isDaemon = true) { runCatching { serve(s) }; clients -= s; s.close() }
                }
            }
        }
    }

    private fun serve(s: Socket) {
        val input = DataInputStream(s.getInputStream())
        while (true) {
            val type = input.readUnsignedByte() shr 4
            var length = 0
            var shift = 0
            do { val b = input.readUnsignedByte(); length = length or ((b and 127) shl shift); shift += 7 } while (b and 128 != 0)
            val body = ByteArray(length).also { input.readFully(it) }
            when (type) {
                1 -> write(s, byteArrayOf(0x20, 2, 0, 0)) // CONNECT → CONNACK
                3 -> { // PUBLISH
                    val n = (body[0].toInt() and 255 shl 8) or (body[1].toInt() and 255)
                    val topic = String(body, 2, n)
                    val payload = String(body, 2 + n, length - 2 - n)
                    received += topic to payload
                    onPublish(topic, payload)
                }
                8 -> { // SUBSCRIBE → SUBACK, one QoS 0 per topic
                    var at = 2
                    var topics = 0
                    while (at < length) { at += 3 + ((body[at].toInt() and 255 shl 8) or (body[at + 1].toInt() and 255)); topics++ }
                    write(s, byteArrayOf(0x90.toByte(), (2 + topics).toByte(), body[0], body[1]) + ByteArray(topics))
                }
                12 -> write(s, byteArrayOf(0xD0.toByte(), 0)) // PINGREQ → PINGRESP
                14 -> return
            }
        }
    }

    private fun write(s: Socket, bytes: ByteArray) = synchronized(s) { s.getOutputStream().apply { write(bytes); flush() } }

    fun send(topic: String, payload: String) {
        val t = topic.toByteArray()
        val body = byteArrayOf((t.size shr 8).toByte(), t.size.toByte()) + t + payload.toByteArray()
        var left = body.size
        var header = byteArrayOf(0x30)
        do { val b = left and 127; left = left shr 7; header += (if (left > 0) b or 128 else b).toByte() } while (left > 0)
        clients.forEach { runCatching { write(it, header + body) } }
    }

    fun dropClients() = clients.forEach { it.close() }

    override fun close() { server.close(); dropClients() }
}

/** Waits for [ready] and fails the test when it doesn't come. */
fun waitUntil(what: String, ready: () -> Boolean) {
    val end = System.currentTimeMillis() + 10_000
    while (!ready()) {
        if (System.currentTimeMillis() > end) throw AssertionError("Timed out waiting for $what")
        Thread.sleep(20)
    }
}
