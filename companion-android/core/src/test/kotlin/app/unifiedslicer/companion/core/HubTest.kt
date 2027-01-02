package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.core.model.ElegooAccount
import app.unifiedslicer.companion.core.model.LanKind
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.net.AuthException
import app.unifiedslicer.companion.core.net.defaultHttpClient
import app.unifiedslicer.companion.core.source.PartialRefreshException
import app.unifiedslicer.companion.core.source.PrinterSource
import app.unifiedslicer.companion.core.source.SourceContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.test.runTest
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException

class HubTest {
    private class Fake(override val account: Account, var fail: Exception? = null) : PrinterSource {
        var closed = false
        var before: suspend () -> Unit = {}
        override suspend fun refresh(): List<PrinterStatus> {
            before()
            fail?.let { throw it }
            return listOf(PrinterStatus(account.id, "d", account.label, "", Brand.OTHER, "test", PrinterState.IDLE))
        }
        override fun close() { closed = true }
    }

    @Test fun keepsLastGoodAndReportsProblems() = runTest {
        val fakes = mutableMapOf<String, Fake>()
        val hub = PrinterHub(SourceContext(defaultHttpClient())) { a, _ -> Fake(a).also { fakes[a.id] = it } }
        val a = LanPrinter("a", "A", LanKind.OCTOPRINT, "h")
        val b = LanPrinter("b", "B", LanKind.OCTOPRINT, "h")
        hub.setAccounts(listOf(a, b))
        assertEquals(2, hub.refresh().printers.size)

        fakes.getValue("b").fail = AuthException("expired")
        val snap = hub.refresh()
        assertEquals(2, snap.printers.size)
        assertTrue(snap.problems.getValue("b").signInExpired)

        hub.setAccounts(listOf(a))
        assertTrue(fakes.getValue("b").closed)
        assertEquals(listOf("a"), hub.refresh().printers.map { it.accountId })
    }

    @Test fun dropsResultsOfAccountsChangedMeanwhile() = runTest {
        val fakes = mutableListOf<Fake>()
        val hub = PrinterHub(SourceContext(defaultHttpClient())) { a, _ -> Fake(a).also { fakes += it } }
        val a = LanPrinter("a", "A", LanKind.OCTOPRINT, "h")
        val b = LanPrinter("b", "B", LanKind.OCTOPRINT, "h")
        hub.setAccounts(listOf(a, b))
        fakes[1].before = { hub.setAccounts(listOf(a)) }
        assertEquals(listOf("a"), hub.refresh().printers.map { it.accountId })

        fakes[0].before = { hub.setAccounts(listOf(a.copy(label = "new"))) }
        assertTrue(hub.refresh().printers.isEmpty())
        // Neither did the old result become the new account's last known one.
        fakes.last().fail = IOException("down")
        assertTrue(hub.refresh().printers.isEmpty())
    }

    @Test fun endedSignInsAreTheRefusedOnes() = runTest {
        val fakes = mutableMapOf<String, Fake>()
        val hub = PrinterHub(SourceContext(defaultHttpClient())) { a, _ -> Fake(a).also { fakes[a.id] = it } }
        fun elegoo(id: String) = ElegooAccount(id, id, "global", "t", "r", 0, id)
        hub.setAccounts(listOf("works", "refused", "down", "slow").map(::elegoo) + LanPrinter("lan", "L", LanKind.OCTOPRINT, "h"))
        fakes.getValue("refused").fail = AuthException("expired")
        fakes.getValue("down").fail = IOException("down")
        fakes.getValue("slow").before = { delay(60_000) }
        fakes.getValue("lan").fail = AuthException("wrong key")
        assertEquals(setOf("refused"), hub.endedSignIns(10_000))
    }

    @Test fun disconnectKeepsTheRunningRefresh() = runTest {
        val fakes = mutableListOf<Fake>()
        val hub = PrinterHub(SourceContext(defaultHttpClient())) { a, _ -> Fake(a).also { fakes += it } }
        hub.setAccounts(listOf(LanPrinter("a", "A", LanKind.OCTOPRINT, "h")))
        fakes[0].before = { hub.disconnect() }
        assertEquals(1, hub.refresh().printers.size)
    }

    @Test fun partialResultOnlyWithoutAnEarlierOne() = runTest {
        lateinit var fake: Fake
        val hub = PrinterHub(SourceContext(defaultHttpClient())) { a, _ -> Fake(a).also { fake = it } }
        val a = LanPrinter("a", "A", LanKind.OCTOPRINT, "h")
        hub.setAccounts(listOf(a))
        val partial = listOf(PrinterStatus("a", "d", "A", "", Brand.OTHER, "test", PrinterState.UNKNOWN))
        fake.fail = PartialRefreshException(partial, IOException("no broker"))
        val first = hub.refresh()
        assertEquals(PrinterState.UNKNOWN, first.printers.single().state)
        assertEquals("no broker", first.problems.getValue("a").message)

        fake.fail = null
        hub.refresh()
        fake.fail = PartialRefreshException(partial, IOException("no broker"))
        assertEquals(PrinterState.IDLE, hub.refresh().printers.single().state)
    }
}
