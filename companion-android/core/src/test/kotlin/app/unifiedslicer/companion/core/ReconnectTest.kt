package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.model.LanKind
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.net.defaultHttpClient
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.net.str
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.source.elegoo.ElegooLanSource
import app.unifiedslicer.companion.core.source.elegoo.SdcpSource
import kotlinx.coroutines.runBlocking
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import org.junit.Assert.assertEquals
import org.junit.Assume.assumeNoException
import org.junit.Test
import java.io.IOException
import java.net.InetAddress

/** The first reading after a reconnect must be the printer's new status. These printers' ports are fixed. */
class ReconnectTest {
    private val ctx = SourceContext(defaultHttpClient())

    @Test fun elegooLan() = runBlocking {
        var status = 2
        var answers = 0
        val broker = try {
            FakeBroker(1883) { topic, payload ->
                val msg = parseJson(payload)
                if (topic.endsWith("/api_register")) {
                    send("elegoo/SN/${msg.str("request_id")}/register_response", """{"error":"ok"}""")
                } else if (msg.int("method") == 1002) {
                    // Slow enough to be noticed when the source doesn't wait for it.
                    Thread.sleep(500)
                    answers++
                    send(topic.replace("api_request", "api_response"), """{"id":1,"method":1002,"result":{"machine_status":{"status":$status}}}""")
                }
            }
        } catch (e: IOException) {
            assumeNoException("port 1883 is taken", e); return@runBlocking
        }
        broker.use {
            val src = ElegooLanSource(LanPrinter("l", "CC2", LanKind.ELEGOO_CC2, "127.0.0.1", serial = "SN"), ctx)
            assertEquals(PrinterState.PRINTING, src.refresh().single().state)
            status = 1
            broker.dropClients()
            Thread.sleep(300) // the client notices; it reconnects by itself only after a second
            assertEquals(PrinterState.IDLE, src.refresh().single().state)
            assertEquals(2, answers)
            src.close()
        }
    }

    @Test fun sdcp() = runBlocking {
        val server = MockWebServer()
        try {
            server.start(InetAddress.getByName("127.0.0.1"), 3030)
        } catch (e: IOException) {
            assumeNoException("port 3030 is taken", e); return@runBlocking
        }
        fun printer(status: String) = MockResponse().withWebSocketUpgrade(object : WebSocketListener() {
            override fun onMessage(webSocket: WebSocket, text: String) {
                if (parseJson(text).obj("Data").int("Cmd") != 0) return
                Thread.sleep(500)
                webSocket.send(status)
            }
            override fun onClosing(webSocket: WebSocket, code: Int, reason: String) { webSocket.close(1000, null) }
        })
        server.enqueue(printer("""{"Status":{"CurrentStatus":[1],"PrintInfo":{"Status":13}}}"""))
        server.enqueue(printer("""{"Status":{"CurrentStatus":[0],"PrintInfo":{"Status":0}}}"""))
        server.use {
            val src = SdcpSource(LanPrinter("l", "CC", LanKind.ELEGOO_SDCP, "127.0.0.1"), ctx)
            assertEquals(PrinterState.PRINTING, src.refresh().single().state)
            src.close()
            assertEquals(PrinterState.IDLE, src.refresh().single().state)
            src.close()
        }
    }
}
