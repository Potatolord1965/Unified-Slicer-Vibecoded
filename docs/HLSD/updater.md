# Updater

Unified Slicer combines OrcaSlicer with code taken from ElegooSlicer, Unlayered Slicer and the
vendor plug-ins. Users never update those parts one by one: every change reaches them as a
Unified Slicer release of this repository, and the app follows that single feed.

## In the app

`UnifiedUpdater` (`src/slic3r/GUI/UnifiedUpdater.*`) asks the GitHub API for the latest release of
`Potatolord1965/Unified-Slicer-Vibecoded` once per start (not in stealth mode). A release is offered
when its tag (`X.Y.Z`, or `vX.Y.Z` for releases before 1.5.0) is newer than `UNIFIED_VERSION` from
`version.inc`; drafts and pre-releases are ignored. `release_unified.yml` tags new releases without
the `v` because this fork keeps OrcaSlicer's own `vX.Y.Z` tags, and a release made on one of those
would point at Orca's old commit.

## Beta channel

A release can be tested on chosen installs before everyone gets it. `release_unified.yml` with
"beta" ticked publishes it as a GitHub pre-release that is not marked latest, so the stable feed
(`releases/latest`) keeps returning the previous release.

An install follows the beta channel when its app config (`UnifiedSlicer.conf` in the data dir) has
`"update_channel": "beta"` in its `app` section, or when it is a pre-release build (`X.Y.Z-beta.N`)
and `update_channel` is not `"stable"`. A pre-release build left on the stable feed would never be
offered the next beta, so it would have to be reinstalled by hand. A beta install then lists the
releases instead and takes the newest non-draft one newer than its own version, pre-releases
included (`UpdateChannel`). Everything after that, signature checks included, is the same as on the
stable channel. There is no switch in the app.

This is a staging channel, not access control: a pre-release's files are public on the releases
page. To ship a tested beta to everyone, edit the release on GitHub so it is no longer a pre-release
and is the latest release.

Nothing pops up at start. While a release is available the top bar shows an update button at its
left end; it and Help > Check for Updates open `UpdateScreen`, which shows the release notes, the
download progress and the actions.

With "Download updates automatically" on (`auto_install_updates`, default true) the package is
downloaded in the background into `<data dir>/updates/` and installed when the app closes. Closing
the main window with an update waiting first asks "Update and relaunch", "Update and close" or
"Cancel", so the user knows the update installs now and picks whether the app opens again. When the
close can't be refused (Windows is shutting down) it installs without relaunching.
"Update and relaunch" on the update screen installs it at once and starts the app again.

## Release assets

The app installs a release only when it carries all of:

- `UnifiedSlicer-<version>-win64.zip`: the install folder, either at the zip root or inside one
  top-level folder, containing `unified-slicer.exe`. `<version>` must be the release's own version.
- `UnifiedSlicer-<version>-win64.zip.sha256`: `sha256sum` output, the SHA-256 of the zip in hex
  followed by the zip's file name.
- `UnifiedSlicer-<version>-win64.zip.sha256.sig`: the Ed25519 signature of the `.sha256` file,
  base64.

`release_unified.yml` signs the `.sha256` file with the `UPDATE_SIGNING_KEY` secret. The app checks
the signature against `RELEASE_PUBLIC_KEY` in `src/slic3r/Utils/UpdateSignature.cpp`, then that the
signed file names the package of the offered version, so neither a changed download nor an older
signed package passed off as a newer release is installed. All requests verify the server's
certificate. A release without the three assets is still shown, with a link to its page.

## Installing

The zip is downloaded straight to disk (`.part`, renamed once its hash matches the signed one) and
hashed again before installing. On exit the app starts an install helper: a PowerShell script passed
with `-EncodedCommand`, so there is no script file to swap, and run without administrator rights. It
waits for the app's process to end and runs `resources/updater/apply_update.ps1` from the install
folder, through UAC (`runas`) when that folder is not writable (Program Files).

Several copies of the app can be open, and each starts a helper on exit. A named mutex
(`Local\UnifiedSlicerUpdate`) lets one helper run at a time; another exits at once. A helper also
installs only once no other process runs the same executable (a process whose path it can't read
counts), waiting up to 30 seconds for one that is still closing, because a running copy locks its
files and `robocopy` would leave the install half-copied. If one is still open, the helper leaves
the update to the last copy to close; when asked to relaunch it logs the failure and restarts.

While it works the helper shows a small window ("Updating Unified Slicer", with whether the app
opens again), so the app doesn't simply vanish for the seconds the install takes. Its text is
translated by the app before it exits. The window is optional: if WinForms can't load, the update
goes ahead without it. The helper's waits poll instead of blocking, to keep the window painted.

`apply_update.ps1` copies the package into a new folder inside the install folder and checks its
hash there, so a program without the same rights can't change it between the check and the copy.
It extracts it, copies it over the install folder with `robocopy`, and deletes what the previous
version installed and this one no longer ships. `.update-manifest.txt` in the install folder lists
what the last update installed; before the first one only the `resources` folder is pruned, since
the folder may also hold the uninstaller or a portable `data_dir`. It writes nothing outside the
install folder and logs to `apply_update.log` there.

The helper then records `installed`, `failed <package>: <reason>` or, when UAC was declined,
`declined <package>` in `<data dir>/updates/apply_update.log`, deletes the installed package, and
restarts the app when asked. Because the helper isn't elevated, neither is the restarted app. A
failure is shown on the update screen at the next start, while the running build is still older than
the package that failed, and the package is retried on the next exit.
A declined package isn't retried at exit, only from "Update and relaunch".

Installing is Windows only. On Linux and macOS the update screen links to the release page.

## Following upstream

`.github/workflows/upstream_watch.yml` runs daily against the versions recorded in
`.github/upstream.json`:

- OrcaSlicer shares this repository's history. A new Orca release is merged on
  `upstream/orca-<tag>` and opened as a pull request when the merge is clean, or reported as an
  issue listing the conflicting files.
- ElegooSlicer, Unlayered Slicer and Bambu Studio have separate histories, so their releases can't be
  merged. Each new one is reported as an issue for a manual port.

Pull requests opened with the workflow token don't start other workflows, so builds for them are
started by hand. Nothing upstream reaches users until a Unified Slicer release is published.
