package app.unifiedslicer.companion.ui

import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.pager.HorizontalPager
import androidx.compose.foundation.pager.PagerState
import androidx.compose.foundation.pager.rememberPagerState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.AccountCircle
import androidx.compose.material.icons.outlined.Explore
import androidx.compose.material.icons.automirrored.outlined.FormatListBulleted
import androidx.compose.material.icons.outlined.Print
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationBarItemDefaults
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.navigation.NavHostController
import androidx.navigation.NavType
import androidx.navigation.compose.NavHost
import androidx.navigation.compose.composable
import androidx.navigation.compose.currentBackStackEntryAsState
import androidx.navigation.compose.rememberNavController
import androidx.navigation.navArgument
import app.unifiedslicer.companion.CompanionApp
import app.unifiedslicer.companion.core.camera.hasCamera
import app.unifiedslicer.companion.core.handoff.mergeAccounts
import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.BambuAccount
import app.unifiedslicer.companion.core.model.CrealityAccount
import app.unifiedslicer.companion.core.model.ElegooAccount
import app.unifiedslicer.companion.core.model.LanKind
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.MarkforgedAccount
import app.unifiedslicer.companion.core.model.PastPrint
import app.unifiedslicer.companion.core.model.PrinterState
import app.unifiedslicer.companion.core.model.PrinterStatus
import app.unifiedslicer.companion.core.search.ModelSite
import app.unifiedslicer.companion.core.source.PrintJob
import app.unifiedslicer.companion.core.source.canBrowseFiles
import app.unifiedslicer.companion.core.source.controlsFor
import app.unifiedslicer.companion.core.source.hasHistory
import app.unifiedslicer.companion.core.source.skipsInBambuHandy
import app.unifiedslicer.companion.core.source.hasTimelapses
import app.unifiedslicer.companion.data.PrintFiles
import app.unifiedslicer.companion.data.StatusWorker
import app.unifiedslicer.companion.ui.add.AddScreen
import app.unifiedslicer.companion.ui.add.BambuLoginScreen
import app.unifiedslicer.companion.ui.add.ComputerSignInScreen
import app.unifiedslicer.companion.ui.add.CrealityLoginScreen
import app.unifiedslicer.companion.ui.add.ElegooLoginScreen
import app.unifiedslicer.companion.ui.add.LanPrinterScreen
import app.unifiedslicer.companion.ui.add.MarkforgedScreen
import app.unifiedslicer.companion.ui.add.ScanScreen
import app.unifiedslicer.companion.ui.theme.color
import app.unifiedslicer.companion.widget.PrinterWidget
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

private val replaceArg = listOf(navArgument("replace") { type = NavType.StringType; nullable = true; defaultValue = null })

private fun editRoute(a: Account) = when (a) {
    is BambuAccount -> "add/bambu?replace=${a.id}"
    is ElegooAccount -> "add/elegoo?replace=${a.id}"
    is CrealityAccount -> "add/creality?replace=${a.id}"
    is MarkforgedAccount -> "add/markforged?replace=${a.id}"
    is LanPrinter -> "add/lan/${a.kind.name}?replace=${a.id}"
}

private enum class Tab(val label: String) { PRINTERS("Printers"), JOBS("Jobs"), DISCOVER("Discover"), YOU("You") }

/** Screens that show live printer status; the app only keeps printers connected while one is open. */
private fun isLive(route: String?, tab: Tab, connected: Boolean) = when {
    route == null -> false
    // Jobs takes its printers from the first status, which it may have to wait for.
    route == "home" -> tab == Tab.PRINTERS || (tab == Tab.JOBS && !connected)
    else -> route.startsWith("printer/") || route == "alerts" || route == "send"
}

/** A printer page to open from outside the app; [askStop] asks there whether to stop the print. */
class PrinterLink(val key: String, val askStop: Boolean)

@Composable
fun CompanionNav(
    app: CompanionApp,
    dark: Boolean,
    openPrinter: PrinterLink?,
    onPrinterOpened: () -> Unit,
    openSignIn: String?,
    onSignInOpened: () -> Unit,
) {
    val nav = rememberNavController()
    val accounts by app.accounts.accounts.collectAsStateWithLifecycle()
    val snapshot by app.printers.snapshot.collectAsStateWithLifecycle()
    val refreshing by app.printers.refreshing.collectAsStateWithLifecycle()
    val send by app.printers.send.collectAsStateWithLifecycle()
    val pendingFile by app.printers.pendingFile.collectAsStateWithLifecycle()
    val pinned by app.settings.pinned.collectAsStateWithLifecycle()
    val alerts by app.alerts.alerts.collectAsStateWithLifecycle()
    // The tabs are pages side by side: swipe between them or tap one in the bar.
    val pages = rememberPagerState { Tab.entries.size }
    // The tab the swipe came to rest on; one that is only being swiped past doesn't connect or drop anything.
    val tab = Tab.entries[pages.settledPage]
    val scope = rememberCoroutineScope()
    var pickError by remember { mutableStateOf<String?>(null) }

    val entry by nav.currentBackStackEntryAsState()
    val route = entry?.destination?.route
    val connected = snapshot != null
    LaunchedEffect(route, tab, connected) { app.liveView.value = isLive(route, tab, connected) }

    fun togglePin(key: String) {
        app.settings.togglePin(key)
        PrinterWidget.update(app, app.printers.snapshot.value, app.settings.pinned.value)
    }

    fun offer(job: PrintJob) {
        app.printers.offerFile(job)
        nav.navigate("send") { launchSingleTop = true }
    }

    fun importFile(uri: Uri) = scope.launch {
        try {
            val (job, ready) = withContext(Dispatchers.IO) { PrintFiles.import(app, uri).let { it to PrintFiles.isPrinterReady(it.file) } }
            if (ready) offer(job)
            else pickError = "${job.name} is not a sliced file. Pick G-code, a sliced 3MF, or a resin file (.goo, .ctb) made for your printer."
        } catch (e: Exception) {
            pickError = e.message ?: "Could not read the file"
        }
    }
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> uri?.let(::importFile) }
    // A cloud app's own chooser (Google Drive, OneDrive, ...), opened from Discover.
    val cloudPicker = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) { r ->
        r.data?.data?.let(::importFile)
    }
    pickError?.let { msg ->
        AlertDialog(
            onDismissRequest = { pickError = null },
            text = { Text(msg) },
            confirmButton = { TextButton(onClick = { pickError = null }) { Text("OK") } },
        )
    }

    // A Unified Slicer sign-in QR code: scanned on the Scan code screen, or opened from the phone's own camera app.
    fun scan() = nav.navigate("scan") { launchSingleTop = true }
    LaunchedEffect(openSignIn) {
        if (openSignIn != null) {
            nav.navigate("signin?code=" + Uri.encode(openSignIn) + "&ask=true") { launchSingleTop = true }
            onSignInOpened()
        }
    }

    LaunchedEffect(openPrinter) {
        if (openPrinter != null) {
            nav.navigate("printer/" + Uri.encode(openPrinter.key) + "?stop=${openPrinter.askStop}")
            onPrinterOpened()
        }
    }

    fun saved(a: Account, nav: NavHostController) {
        // The same login added again replaces the saved one rather than listing its printers twice.
        val known = app.accounts.accounts.value
        app.accounts.add(if (known.any { it.id == a.id }) a else mergeAccounts(known, listOf(a)).single())
        pages.requestScrollToPage(Tab.PRINTERS.ordinal)
        nav.popBackStack("home", inclusive = false)
    }

    var again by remember { mutableStateOf<JobEntry?>(null) }
    fun printAgain(p: PrinterStatus, job: PastPrint): (() -> Unit)? =
        if (canPrintAgain(accounts.firstOrNull { it.id == p.accountId }, job)) ({ again = JobEntry(p, job) }) else null
    again?.let { e ->
        val onClose = { again = null }
        if (accounts.any { it.id == e.printer.accountId && it is BambuAccount }) BambuHandyDialog(e.job, onClose)
        else PrintAgainDialog(e, { app.printers.reprint(e.printer, e.job) }, { print, choice -> app.printers.printAgain(e.printer, print, choice) }, onClose)
    }

    fun openPrinterPage(key: String) = nav.navigate("printer/" + Uri.encode(key))

    NavHost(nav, startDestination = "home") {
        composable("home") {
            HomeScaffold(pages, onTab = { scope.launch { pages.animateScrollToPage(it.ordinal) } }) { shown ->
                when (shown) {
                    Tab.PRINTERS -> Column {
                        UpdateBanner(app.updater, Modifier.padding(start = 20.dp, end = 20.dp, top = 12.dp))
                        WidgetBanner(app.widgets, Modifier.padding(start = 20.dp, end = 20.dp, top = 12.dp))
                        PrintersScreen(
                            accounts, snapshot, refreshing, pinned,
                            alertCount = alerts.count { it.visible(System.currentTimeMillis()) },
                            onRefresh = { app.printers.refreshAsync() },
                            onOpen = ::openPrinterPage,
                            onTogglePin = ::togglePin,
                            onAdd = { nav.navigate("add") },
                            onAlerts = { nav.navigate("alerts") },
                            onAccounts = { scope.launch { pages.animateScrollToPage(Tab.YOU.ordinal) } },
                            onSignIn = { nav.navigate(editRoute(it)) },
                            pinnedActions = { p ->
                                val account = accounts.firstOrNull { it.id == p.accountId }
                                PinnedCardActions(
                                    controls = account?.let(::controlsFor).orEmpty(),
                                    camera = if (account != null && hasCamera(account) && p.state != PrinterState.OFFLINE) {
                                        { CameraPanel(app.printers, p, p.brand.color()) }
                                    } else null,
                                    onCommand = { app.printers.control(p, it) },
                                )
                            },
                        )
                    }
                    Tab.JOBS -> {
                        val printers = snapshot?.printers.orEmpty()
                        val byId = accounts.associateBy { it.id }
                        JobsScreen(
                            connecting = snapshot == null && accounts.isNotEmpty(),
                            printers = printers,
                            withHistory = printers.filter { p -> byId[p.accountId]?.let(::hasHistory) == true },
                            load = { app.printers.history(it) },
                            onOpen = ::openPrinterPage,
                            onPrintAgain = ::printAgain,
                        )
                    }
                    Tab.DISCOVER -> DiscoverScreen(
                        send, app.search,
                        onOpenModel = { nav.navigate("site/${it.site.name}?url=" + Uri.encode(it.url)) },
                        onOpenSite = { nav.navigate("site/${it.name}") },
                        onPickFile = { picker.launch(arrayOf("*/*")) },
                        onPickFrom = { c ->
                            runCatching { cloudPicker.launch(cloudPickIntent(c.packageName)) }
                                .onFailure { pickError = "Couldn't open ${c.name}. Use Choose file instead." }
                        },
                        onShowSend = { nav.navigate("send") { launchSingleTop = true } },
                    )
                    Tab.YOU -> YouScreen(
                        accounts, snapshot, app.settings, app.updater, appVersion(app),
                        onScan = { scan() },
                        onAdd = { nav.navigate("add") },
                        onEdit = { nav.navigate(editRoute(it)) },
                        onRemove = { app.accounts.remove(it.id) },
                        onBackgroundChanged = { StatusWorker.schedule(app, it) },
                    )
                }
            }
        }
        composable("printer/{key}?stop={stop}", listOf(navArgument("stop") { type = NavType.BoolType; defaultValue = false })) { e ->
            val key = e.arguments?.getString("key")?.let { Uri.decode(it) }
            val printer = snapshot?.printers?.firstOrNull { it.key == key }
            val account = accounts.firstOrNull { it.id == printer?.accountId }
            val extras = PrinterPageExtras(
                camera = if (printer != null && account != null && hasCamera(account) && printer.state != PrinterState.OFFLINE) {
                    { CameraPanel(app.printers, printer, printer.brand.color()) }
                } else null,
                noCamera = when {
                    printer?.state == PrinterState.OFFLINE -> "The printer is offline"
                    account is LanPrinter -> "This printer has no camera the app can show"
                    // Only these makes' printers have a camera the app can show when added on the network.
                    account is BambuAccount || account is CrealityAccount ->
                        "Live video from ${account.kindLabel} isn't available in this app. Add the printer on your network to watch it."
                    else -> "Live video from ${account?.kindLabel ?: "the cloud"} isn't available in this app."
                },
                files = if (printer != null && account != null && canBrowseFiles(account)) ({ app.printers.files(printer) }) else null,
                printFile = { f -> printer?.let { app.printers.printFile(it, f) } ?: "The printer is gone" },
                history = if (printer != null && account != null && hasHistory(account)) ({ app.printers.history(printer) }) else null,
                skipObjects = if (printer != null && account != null && skipsInBambuHandy(account, printer.state)) ({ openBambuHandy(app) }) else null,
                timelapses = if (printer != null && account != null && hasTimelapses(account)) TimelapseAccess(
                    load = { app.printers.timelapses(printer) },
                    fetch = { video, onProgress -> app.printers.fetchTimelapse(app, printer, video, onProgress) },
                ) else null,
                onPrintAgain = { job -> printer?.let { printAgain(it, job) } },
            )
            PrinterScreen(
                p = printer,
                missing = when {
                    // The key is "accountId/deviceId".
                    accounts.none { key != null && key.startsWith(it.id + "/") } -> "This printer is no longer on your accounts."
                    snapshot == null -> "Connecting…"
                    else -> snapshot?.problems?.values?.firstOrNull { key != null && key.startsWith(it.accountId + "/") }?.message
                        ?: "This printer is no longer on your accounts."
                },
                controls = account?.let(::controlsFor).orEmpty(),
                askStop = e.arguments?.getBoolean("stop") == true,
                pinned = key != null && key in pinned,
                extras = extras,
                onCommand = { command -> printer?.let { app.printers.control(it, command) } },
                onTogglePin = { key?.let(::togglePin) },
                onBack = { nav.popBackStack() },
            )
        }
        composable("alerts") {
            AlertsScreen(app.alerts, alerts, onOpenPrinter = ::openPrinterPage, onBack = { nav.popBackStack() })
        }
        composable(
            "site/{site}?url={url}",
            arguments = listOf(navArgument("url") { type = NavType.StringType; nullable = true; defaultValue = null }),
        ) { e ->
            val site = runCatching { ModelSite.valueOf(e.arguments?.getString("site").orEmpty()) }.getOrDefault(ModelSite.MAKERWORLD)
            BrowserScreen(site, e.arguments?.getString("url") ?: site.url, app.http, onBack = { nav.popBackStack() }, onFile = { offer(it) })
        }
        composable("send") {
            SendScreen(
                pendingFile, accounts, snapshot, send,
                onSend = { printer, job -> app.printers.startSend(printer, job) },
                onCancel = { app.printers.cancelSend() },
                onClose = {
                    val s = send
                    when {
                        s == null || s.running -> nav.popBackStack()
                        s.done -> {
                            app.printers.clearSend()
                            // Another file picked during the send stays, to be sent next.
                            if (pendingFile == null || pendingFile == s.job) { app.printers.offerFile(null); nav.popBackStack() }
                        }
                        else -> app.printers.clearSend() // failed: back to the printer choice to retry
                    }
                },
            )
        }
        composable("scan") {
            ScanScreen(
                onCode = { code ->
                    nav.navigate("signin?code=" + Uri.encode(code)) { popUpTo("scan") { inclusive = true } }
                },
                onClose = { nav.popBackStack() },
            )
        }
        composable("add") { AddScreen(onBack = { nav.popBackStack() }, onPick = { nav.navigate("add/$it") }, onScan = { scan() }) }
        composable(
            "signin?code={code}&ask={ask}",
            arguments = listOf(
                navArgument("code") { type = NavType.StringType; defaultValue = "" },
                navArgument("ask") { type = NavType.BoolType; defaultValue = false },
            ),
        ) { e ->
            ComputerSignInScreen(
                codeText = e.arguments?.getString("code").orEmpty(),
                askFirst = e.arguments?.getBoolean("ask") ?: true,
                http = app.http,
                saved = accounts,
                expired = snapshot?.problems.orEmpty().filterValues { it.signInExpired }.keys,
                onBack = { nav.popBackStack() },
                onScanAgain = { nav.navigate("scan") { popUpTo("home") } },
                onImport = { incoming ->
                    mergeAccounts(app.accounts.accounts.value, incoming).forEach { app.accounts.add(it) }
                    app.printers.refreshAsync()
                },
                onDone = {
                    pages.requestScrollToPage(Tab.PRINTERS.ordinal)
                    nav.popBackStack("home", inclusive = false)
                },
            )
        }
        composable("add/bambu?replace={replace}", arguments = replaceArg) { e ->
            BambuLoginScreen(app.http, e.arguments?.getString("replace"), { nav.popBackStack() }) { saved(it, nav) }
        }
        composable("add/elegoo?replace={replace}", arguments = replaceArg) { e ->
            ElegooLoginScreen(e.arguments?.getString("replace"), dark, { nav.popBackStack() }) { saved(it, nav) }
        }
        composable("add/creality?replace={replace}", arguments = replaceArg) { e ->
            CrealityLoginScreen(app.http, e.arguments?.getString("replace"), { nav.popBackStack() }) { saved(it, nav) }
        }
        composable("add/markforged?replace={replace}", arguments = replaceArg) { e ->
            MarkforgedScreen(app.http, e.arguments?.getString("replace"), { nav.popBackStack() }) { saved(it, nav) }
        }
        composable("add/lan/{kind}?replace={replace}", arguments = replaceArg) { e ->
            val kind = runCatching { LanKind.valueOf(e.arguments?.getString("kind").orEmpty()) }.getOrDefault(LanKind.MOONRAKER)
            val existing = e.arguments?.getString("replace")?.let { id -> accounts.firstOrNull { it.id == id } as? LanPrinter }
            LanPrinterScreen(kind, existing, { nav.popBackStack() }) { saved(it, nav) }
        }
    }
}

private fun appVersion(app: CompanionApp): String =
    runCatching { app.packageManager.getPackageInfo(app.packageName, 0).versionName }.getOrNull().orEmpty()

@Composable
private fun HomeScaffold(pages: PagerState, onTab: (Tab) -> Unit, content: @Composable (Tab) -> Unit) {
    Scaffold(
        containerColor = MaterialTheme.colorScheme.background,
        bottomBar = {
            NavigationBar(containerColor = MaterialTheme.colorScheme.surfaceContainerLow) {
                val icons = mapOf(
                    Tab.PRINTERS to Icons.Outlined.Print,
                    Tab.JOBS to Icons.AutoMirrored.Outlined.FormatListBulleted,
                    Tab.DISCOVER to Icons.Outlined.Explore,
                    Tab.YOU to Icons.Outlined.AccountCircle,
                )
                Tab.entries.forEach { t ->
                    NavigationBarItem(
                        selected = pages.targetPage == t.ordinal,
                        onClick = { onTab(t) },
                        icon = { Icon(icons.getValue(t), null) },
                        label = { Text(t.label) },
                        colors = NavigationBarItemDefaults.colors(indicatorColor = MaterialTheme.colorScheme.secondaryContainer),
                    )
                }
            }
        },
    ) { padding ->
        HorizontalPager(pages, Modifier.padding(padding).fillMaxSize(), verticalAlignment = Alignment.Top) { page ->
            Box(Modifier.fillMaxSize()) { content(Tab.entries[page]) }
        }
    }
}
