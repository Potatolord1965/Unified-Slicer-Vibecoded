package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.BambuAccount
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.net.AuthException
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.net.str
import app.unifiedslicer.companion.core.source.PartialRefreshException
import app.unifiedslicer.companion.core.source.PrinterCommand
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.source.bambu.BambuAuth
import app.unifiedslicer.companion.core.source.bambu.BambuCloudSource
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.IOException
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.atomic.AtomicInteger

class BambuCloudTest {
    private val account = BambuAccount("b", "x", accessToken = "old", refreshToken = "r1", uid = "1")
    private val twoPrinters = """{"devices":[{"dev_id":"A","name":"On","online":true},{"dev_id":"B","name":"Off","online":false}]}"""
    private val renewed = """{"accessToken":"new","refreshToken":"r2"}"""

    /** Nothing listens on port 1. */
    private val noBroker = "tcp://127.0.0.1:1"

    private fun answering(broker: FakeBroker, topic: String, payload: String, state: () -> String) {
        val serial = topic.split('/')[1]
        val print = parseJson(payload).obj("print")
        if (print == null) broker.send("device/$serial/report", """{"print":{"command":"push_status","msg":0,"gcode_state":"${state()}"}}""")
        else broker.send("device/$serial/report", """{"print":{"command":"${print.str("command")}","sequence_id":"${print.str("sequence_id")}","result":"success"}}""")
    }

    @Test fun listsPrintersWhenTheBrokerIsOut() = runBlocking {
        val ctx = SourceContext(fakeHttp { 200 to twoPrinters })
        val src = BambuCloudSource(account, ctx, noBroker)
        try {
            src.refresh()
            fail("expected an error")
        } catch (e: PartialRefreshException) {
            assertEquals(listOf(PrinterState.UNKNOWN, PrinterState.OFFLINE), e.printers.map { it.state })
        }
        val hub = PrinterHub(ctx) { a, c -> BambuCloudSource(a as BambuAccount, c, noBroker) }
        hub.setAccounts(listOf(account))
        val snap = hub.refresh()
        assertEquals(listOf("On", "Off"), snap.printers.map { it.name })
        assertFalse(snap.problems.getValue("b").signInExpired)
        hub.close()
        src.close()
    }

    @Test fun replyWithoutDeviceListIsAnError() = runBlocking {
        fun source(body: String) = BambuCloudSource(account, SourceContext(fakeHttp { 200 to body }), noBroker)
        assertTrue(source("""{"devices":[]}""").refresh().isEmpty())
        assertTrue(source("""{"devices":null}""").refresh().isEmpty())
        try {
            source("""{"message":"busy"}""").refresh()
            fail("expected an error")
        } catch (e: IOException) {
            assertTrue(e.message!!.startsWith("Unexpected reply"))
        }
    }

    @Test fun busyServerDoesNotEndTheSignIn() = runBlocking {
        suspend fun refreshError(code: Int) = try {
            BambuAuth(fakeHttp { code to """{"error":"no"}""" }).refresh(account)
            throw AssertionError("expected an error")
        } catch (e: IOException) {
            e
        }
        assertFalse(refreshError(503) is AuthException)
        assertFalse(refreshError(429) is AuthException)
        assertTrue(refreshError(400) is AuthException)
        assertTrue(refreshError(401) is AuthException)
    }

    @Test fun renewsOnceForParallelCallers() = runBlocking {
        val renewals = AtomicInteger()
        val rejected = CountDownLatch(4) // all four are refused before the first renewal
        val saved = CopyOnWriteArrayList<Account>()
        val http = fakeHttp { r ->
            when {
                r.url.encodedPath.endsWith("/refreshtoken") -> { renewals.incrementAndGet(); 200 to renewed }
                r.header("Authorization") == "Bearer old" -> { rejected.countDown(); rejected.await(); 401 to "{}" }
                else -> 200 to """{"hits":[]}"""
            }
        }
        val src = BambuCloudSource(account, SourceContext(http, { saved += it }), noBroker)
        List(4) { async(Dispatchers.Default) { src.history("A") } }.awaitAll()
        assertEquals(1, renewals.get())
        assertEquals(listOf("r2"), saved.map { (it as BambuAccount).refreshToken })
    }

    @Test fun cancelledRenewalIsStillSaved() = runBlocking {
        val asked = CompletableDeferred<Unit>()
        val go = CountDownLatch(1)
        val saved = CopyOnWriteArrayList<Account>()
        val http = fakeHttp { r ->
            if (r.url.encodedPath.endsWith("/refreshtoken")) { asked.complete(Unit); go.await(); 200 to renewed } else 401 to "{}"
        }
        val src = BambuCloudSource(account, SourceContext(http, { saved += it }), noBroker)
        val job = launch(Dispatchers.Default) { src.refresh() }
        asked.await()
        job.cancel()
        go.countDown()
        job.join()
        assertEquals("new", (saved.single() as BambuAccount).accessToken)
        assertEquals("new", src.account.accessToken)
    }

    @Test fun controlLoadsTheDeviceListFirst() = runBlocking {
        FakeBroker { topic, payload -> answering(this, topic, payload) { "RUNNING" } }.use { broker ->
            val src = BambuCloudSource(account, SourceContext(fakeHttp { 200 to twoPrinters }), broker.uri)
            src.control("A", PrinterCommand.Pause)
            assertTrue(broker.received.any { (topic, payload) -> topic == "device/A/request" && "\"pause\"" in payload })
            src.close()
        }
    }

    @Test fun printerBackOnlineIsAskedAgain() = runBlocking {
        var online = true
        var state = "RUNNING"
        FakeBroker { topic, payload -> answering(this, topic, payload) { state } }.use { broker ->
            val http = fakeHttp { 200 to """{"devices":[{"dev_id":"A","online":$online}]}""" }
            val src = BambuCloudSource(account, SourceContext(http), broker.uri)
            // The device list is only read again after a minute.
            fun expireList() = BambuCloudSource::class.java.getDeclaredField("devicesAt").apply { isAccessible = true }.setLong(src, 0L)
            assertEquals(PrinterState.PRINTING, src.refresh().single().state)
            online = false
            expireList()
            assertEquals(PrinterState.OFFLINE, src.refresh().single().state)
            val asked = broker.received.size
            online = true
            state = "IDLE"
            expireList()
            assertTrue(src.refresh().single().state != PrinterState.PRINTING)
            waitUntil("a new status request") { broker.received.size == asked + 1 }
            waitUntil("the new report") { runBlocking { src.refresh().single().state == PrinterState.IDLE } }
            assertEquals(asked + 1, broker.received.size)
            src.close()
        }
    }
}
