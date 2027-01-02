package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.ElegooAccount
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.net.AuthException
import app.unifiedslicer.companion.core.source.SourceContext
import app.unifiedslicer.companion.core.source.elegoo.ElegooCloudSource
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import okhttp3.Request
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.atomic.AtomicInteger

class ElegooCloudTest {
    private val account = ElegooAccount("e", "x", accessToken = "old", refreshToken = "r1", userId = "1")
    private val list = """{"code":0,"data":[{"serialNo":"A","online":true},{"serialNo":"B","online":true},{"serialNo":"C","online":false}]}"""
    private val idle = """{"code":0,"data":{"machine_status":[{"reportLinkKey":"status","reportValue":"1"}]}}"""
    private val renewed = """{"code":0,"data":{"accessToken":"new","refreshToken":"r2"}}"""

    private fun source(saved: MutableList<Account> = mutableListOf(), answer: (Request) -> Pair<Int, String>) =
        ElegooCloudSource(account, SourceContext(fakeHttp(answer), { saved += it }))

    private fun isList(r: Request) = r.url.encodedPath.endsWith("/device/list")
    private fun isRenewal(r: Request) = r.url.encodedPath.endsWith("/token/refresh")

    private suspend fun errorOf(src: ElegooCloudSource): IOException = try {
        src.refresh()
        throw AssertionError("expected an error")
    } catch (e: IOException) {
        e
    }

    @Test fun oneFailingPrinterKeepsTheOthers() = runBlocking {
        val src = source { r ->
            when {
                isList(r) -> 200 to list
                r.url.queryParameter("deviceCode") == "A" -> throw IOException("reset")
                else -> 200 to idle
            }
        }
        assertEquals(listOf(PrinterState.UNKNOWN, PrinterState.IDLE, PrinterState.OFFLINE), src.refresh().map { it.state })
    }

    @Test fun noReportAtAll() = runBlocking {
        // The network or the service is gone: an error, so the hub keeps the last known printers.
        assertEquals("reset", errorOf(source { r -> if (isList(r)) 200 to list else throw IOException("reset") }).message)
        errorOf(source { r -> if (isList(r)) 200 to list else 503 to "" })
        // The service has an answer, just no report for these printers.
        val states = source { r -> 200 to if (isList(r)) list else """{"code":500,"msg":"no data"}""" }.refresh().map { it.state }
        assertEquals(listOf(PrinterState.UNKNOWN, PrinterState.UNKNOWN, PrinterState.OFFLINE), states)
    }

    @Test fun busyServerDoesNotEndTheSignIn() = runBlocking {
        fun renewalAnswers(code: Int, body: String) = source { r -> if (isRenewal(r)) code to body else 401 to "" }
        assertFalse(errorOf(renewalAnswers(503, "")) is AuthException)
        assertFalse(errorOf(renewalAnswers(429, "")) is AuthException)
        assertTrue(errorOf(renewalAnswers(400, "")) is AuthException)
        assertFalse(errorOf(renewalAnswers(200, """{"code":500}""")) is AuthException)
        assertTrue(errorOf(renewalAnswers(200, """{"code":400}""")) is AuthException)
        assertTrue(errorOf(renewalAnswers(200, """{"code":401}""")) is AuthException)
    }

    @Test fun renewsOnceForParallelReports() = runBlocking {
        val renewals = AtomicInteger()
        val rejected = CountDownLatch(2) // both reports are refused before the first renewal
        val saved = CopyOnWriteArrayList<Account>()
        val src = source(saved) { r ->
            when {
                isRenewal(r) -> { renewals.incrementAndGet(); 200 to renewed }
                isList(r) -> 200 to list
                r.header("Authorization") == "Bearer old" -> { rejected.countDown(); rejected.await(); 200 to """{"code":401}""" }
                else -> 200 to idle
            }
        }
        assertEquals(PrinterState.IDLE, src.refresh().first().state)
        assertEquals(1, renewals.get())
        assertEquals(listOf("r2"), saved.map { (it as ElegooAccount).refreshToken })
    }

    @Test fun cancelledRenewalIsStillSaved() = runBlocking {
        val asked = CompletableDeferred<Unit>()
        val go = CountDownLatch(1)
        val saved = CopyOnWriteArrayList<Account>()
        val src = source(saved) { r -> if (isRenewal(r)) { asked.complete(Unit); go.await(); 200 to renewed } else 401 to "" }
        val job = launch(Dispatchers.Default) { src.refresh() }
        asked.await()
        job.cancel()
        go.countDown()
        job.join()
        assertEquals("r2", (saved.single() as ElegooAccount).refreshToken)
    }
}
