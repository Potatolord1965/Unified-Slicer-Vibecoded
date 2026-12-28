# Home tab: model sites

The Home tab's nav column (`resources/web/homepage`) lists five model sites under **Models**:
Unlayered Universe, MakerWorld, Nexprint, Snapmaker Space and Thingiverse. Picking one shows that site in a native
web view beside the nav column (`WebViewPanel::set_model_site`), the same side-by-side layout the
OrcaCloud pane uses. The homepage is then sized to the nav column only.

## One view per site, preloaded

Each site has its own `ModelSiteView` (`src/slic3r/GUI/ModelSiteView.{hpp,cpp}`), a panel holding
the site's web view and, for MakerWorld, its toolbar. Views are kept for the life of the Home tab,
so switching sites never reloads a page and each keeps its own history and sign-in.

Once the homepage has loaded, `WebViewPanel::preload_model_sites` creates the views hidden
and loads one site per timer tick (800 ms apart), so a model tab opens on a page that is already
there and the views do not all start loading together with the homepage.

## Each site hosted like its own slicer

| Site | Hosted as | Page ↔ app |
|---|---|---|
| Unlayered Universe | Unlayered Slicer's Universe tab: `https://unlayered3d.com/universe?host=unlayered-slicer` (override: app config `model_site_unlayered_url`) | The subset of Unlayered Slicer's web-app bridge (protocol v1, `WEB_APP_BRIDGE.md` in its source) the page uses: `slicer.getInfo`, `slicer.openProjectFromUrl`, `slicer.selectPreset` (printer only) and `slicer.installPrinterPreset`. Same shim (`window.__slicerBridge`), envelope, per-document token and error codes, so the page runs unchanged. |
| MakerWorld | Bambu Studio's Online Models: `{host}{lang}/studio/webview?from=bambustudio`, with its Back / Refresh / Open in browser toolbar | Signed in to Bambu, the first load goes through `{host}api/sign-in/ticket` with a bind ticket from the Bambu network plug-in. Page commands (`makerworld_model_open`, ...) go to `GUI_App::handle_web_request`, as in Bambu Studio. |
| Nexprint | ElegooSlicer's Online Models: `https://www.nexprint.com/elegooSlicer` (`nexprint.cn` for the China region), with its user agent and `language`, `region`, `theme`, `deviceId` parameters | ElegooSlicer's page protocol (`report.*` requests, `client.*` events through `HandleStudio`) answered from the Elegoo account in `ElegooCloud`; `report.refreshToken` and `report.notLogged` first check that sign-in with Elegoo, renewing an expired one; without a sign-in, `report.notLogged` opens the Elegoo sign-in. |
| Snapmaker Space | The plain site, `https://space.snapmaker.com`, with the toolbar | None. Its own Snapmaker sign-in, kept in the pane. |
| Thingiverse | The plain site | None. |

Pop-ups a site opens (`window.open`, `target=_blank`), sign-in windows above all, open in an app
window that hosts the child web view the event carries (`wxEVT_WEBVIEW_NEWWINDOW_FEATURES`), so the
opener relationship holds and an OAuth pop-up can hand its result back to the pane. Links to other
apps (`mailto:` and the like) go to the system.

Thingiverse also gets the toolbar, with an **Open copied link** button: a sign-in or confirmation
link that arrives by email is copied and opened in the pane, so the session lands in the app.

On every site, a link to a model file or an "Open in slicer" link (`bambustudio://`, `cura://`,
`elegooslicer://`, ...) is imported into the plater through `GUI_App::start_download`. Only https
pages on the five model sites' domains (`is_model_site_page`) import straight away: a pane or pop-up
that has wandered elsewhere gets a yes/no question naming the page's host first, so any web page
can't push files into the app.

A downloaded project can carry post-processing scripts, which run as programs on this computer
whenever G-code is exported. Every download path opens its file through `Plater::load_downloaded`,
which compares the process's scripts before and after the load; scripts the file brought in stay
only after the user says yes in a dialog that lists them (No is the default).

## Unlayered account

Signing in to Universe follows Unlayered Slicer's account provider protocol
(`ACCOUNT_PROVIDER_PROTOCOL.md` in its source), with `https://unlayered3d.com` as the provider:

- The page's navigation to `/login?next=…` is intercepted. The app starts a device hand-off
  (`/api/login/handoff/start`), shows the provider's `/auth/slicer?id=…` page in an app window
  (with a button to finish in the system browser instead), and polls `/api/slicer/device/collect`
  every 2 s for up to 290 s. Closing the window does not stop the poll.
- The device token goes to the OS credential store (`wxSecretStore`, service
  `UnifiedSlicer/UnlayeredAccount`, or that name plus the data folder's id, see
  [separate-data-folders.md](separate-data-folders.md)). A `401` from the provider deletes it.
- With a token, the pane is signed in through `/api/slicer/web-session`, both on its first load and
  after a sign-in, and `slicer.getInfo` reports `account.signedIn` with the provider origin.

## MakerWorld and Nexprint message constraints

- Page messages are honoured only while the main document is on the site's own https origin.
- On WebKit (macOS, Linux) every frame can post to the `wx` handler, so an ad's iframe on a trusted
  page would pass that check. A document-start user script (`WebView::AddTopFrameMessageToken`)
  makes the top frame's `wx.postMessage` prefix a random token that sub-frames never see, and
  messages without it are dropped. WebView2 delivers top-frame messages only, so Windows needs none.
  The Elegoo sign-in window uses the same guard.

## Unlayered bridge constraints

- The shim is injected, and requests are honoured, only while the main document is on
  `https://unlayered3d.com`. A fresh 256-bit token is minted on each load and any navigation voids it.
- Downloads are https only, from the page's host, `*.unlayered3d.com` or `*.vercel-storage.com`
  (where Universe redirects its downloads). Models are capped at 256 MiB, printer profiles at 4 MiB,
  and a `sha256` sent by the page is checked.
- A printer profile is never installed without the user's yes in a native dialog that lists the
  printer, bed, nozzle, flavor and any custom G-code line touching firmware, files, the network or
  safety limits. Print-host settings and local bed texture/model paths are stripped whatever the
  file says, a name a system preset uses is refused, and a parent that is not installed is dropped
  (shared profiles are flattened).

## Collapsible nav column

The nav column collapses to icons (`body.nav-collapsed`, toggled by the button at its bottom and
remembered in the page's local storage). The page tells the app with `homepage_nav_collapsed`, and
`WebViewPanel::set_nav_collapsed` sizes the homepage to the narrow column while a side pane is open.
