# Anycubic Cloud

Anycubic's Wi-Fi resin printers (Photon M3 Premium, Mono M5, M5s, M5s Pro, M7 Pro, M7 Max, Mono 4 Ultra,
P1, P1 Max) accept prints only from Anycubic Cloud: they have no protocol on the local network. The app
talks to the cloud the way Anycubic's website does, so these printers print from the Print button, show
on the Device tab and sign in on the Accounts tab like the other services. Anycubic publishes no API; the
calls follow the GPL-licensed hass-anycubic_cloud project and are listed in
`src/slic3r/Utils/AnycubicCloud.hpp`. Nothing here has been checked against a real printer or account.

## Pieces

| Code | Role |
|------|------|
| `Utils/AnycubicCloud` | The client: signed requests, the account's printers and running jobs, the upload, print orders, and the saved sign-in (`SessionStore`). Parsing and signing are free functions, unit tested in `tests/slic3rutils/test_anycubic_cloud.cpp`. |
| `Utils/AnycubicCloudHost` | The print host for host type `anycubic_cloud`: uploads the sliced file as a temporary cloud file and orders the printer to print it. |
| `Utils/AnycubicHandoff`, `GUI/AnycubicHandoffDialog` | "Save file instead": saves the file for the user to print from Anycubic's own app or website. |
| `GUI/AnycubicDialogs` | The sign-in window, the printer choice when printing, and a printer's status page with pause, resume and stop. |
| `GUI/DeviceHub/AnycubicProvider` | The Device tab entry and the accounts (`CloudAccountSet`). |

## Signing in

Every call carries headers signed with the application id and secret Anycubic's own website and slicer
use (md5 of id, timestamp, version, secret and a nonce), plus the user token as `XX-Token`. The token
comes from one of:

- **The website** (default). The sign-in window hosts `cloud-universe.anycubic.com` in a web view; the
  user signs in on Anycubic's own pages, and the window reads the token the site keeps in
  `localStorage["XX-Token"]`. It reads it only while the view is on that site (`is_website_page()`), and
  a token that fails once is not tried again, so an old one left in the page's storage can't loop. The web
  view keeps the site's storage between runs, so the first page of each sign-in drops any token there
  and reloads: the window takes only the account signed in to now, which matters when adding another.
- **Anycubic Slicer Next** (Windows), when the user asks for it. Its settings folder
  (`%APPDATA%\AnycubicSlicerNext`) holds an access token, which `loginWithAccessToken` trades for a user
  token: in `AnycubicSlicerNext.conf` up to 1.4.0, and, since later versions encrypt it there, in the
  newest `log\debug_*.log` that has one (`slicer_next_access_token()`). Those calls use the slicer's header values
  (`AuthMode::Slicer`), and an expired user token is renewed from the access token automatically.
- **A pasted token**, for when the web view can't sign in.

The active account is kept sealed (`SecretBox`) in `<data_dir>/anycubic_cloud.json`; the others in the
shared `CloudAccountSet` file. Every account stays signed in at once (`accounts_at_once()`): the Device
tab lists each one's printers with its own token, and the send dialog prints with the token of the
printer's account.

## Printing

The Wi-Fi resin printer profiles set `host_type` to `anycubic_cloud`, so Print appears without a
connection. Print asks which printer prints the file: the dialog lists every signed-in account's printers
of the right kind (resin for a resin file, otherwise FDM), ready ones first, and allows only an online,
idle one. The choice and its account's sign-in go to the upload queue in the upload's extended info, and
`AnycubicCloudHost` then:

1. reserves temporary cloud space (`lockStorageSpace`, `is_temp_file` 1) and gets a signed storage URL;
2. PUTs the file there (no token goes to the storage);
3. registers it (`newUploadFile`), which gives the cloud file id, and releases the reservation;
4. orders the printer to print it (`sendOrder` order 1 with the file id and `is_delete_file` 1, so the
   cloud deletes the file afterwards). The cloud may not find a file it registered a moment ago, so
   that order is retried twice, three seconds apart.

The dialog also offers "Sign in" while no account is signed in or a sign-in expired, and always **Save file
instead**, which needs no account: `AnycubicHandoff` copies the file to the download folder set in Preferences
(numbered rather than overwriting) and opens a dialog with buttons for the Anycubic Cloud website, the file's
folder and, for resin files, an installed Photon Workshop.

The file format is the printer's own (`sla_archive_format`); the cloud and printer take it as it is.

## Device tab

`AnycubicProvider` lists `getPrinters` (online state, busy flag) with the progress of the account's
running jobs (`getProjects`, `print_status` 1), at most every 20 seconds. Opening a printer shows its
status, the running job and its progress, refreshed every 15 seconds, with pause (order 2), resume (3) and
stop (4), which act on the running job's project id.

An account without printers and a token the cloud no longer takes both answer `getPrinters` with no data, so
the client asks for the user's profile to tell them apart. An expired sign-in is marked on the Accounts tab.

## Constraints

- The service can be turned off remotely like the others (key `anycubic`, see
  [device-hub.md](device-hub.md#turning-a-service-off)); saving the file still works.
- The phone app has no Anycubic client, so phone account sync leaves these accounts out.
- The website's application id and secret are Anycubic's; using them presents the app as Anycubic's own
  website, as the Creality and Snapmaker clients do for their services.
- Anycubic can change or block these calls at any time; failures are shown with the cloud's own message.
- Live status over MQTT (which the phone app uses) is not implemented; the Device tab polls.
