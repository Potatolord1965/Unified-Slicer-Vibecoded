# Bambu network library: every account live

Bambu Lab's network plug-in (`bambu_networking`) holds one signed-in user, so only that account's
printers are live on the Printer page and in Bambu's print dialog (see
[accounts-tab.md](accounts-tab.md#bambu)). [Open Bambu Networking](https://github.com/persano/open-bamboo-networking)
(AGPL-3.0) is a drop-in replacement for that library. This project builds it with patches that
connect every saved Bambu account at once, and the Accounts tab can switch to it.

## The library

`bambu-network/` holds what is built: `upstream.env` pins the upstream repository and commit and the
plug-in series the build reports (`<series>.99`), and `patches/` holds our changes, applied in order.
The patch adds three C exports:

| Export | Does |
|---|---|
| `obn_multi_account_version()` | 1 |
| `obn_multi_account_set(json)` | Replaces the extra accounts: `{"accounts":[{"user_id","access_token","label"}]}`. Returns how many it kept (the signed-in account and repeats are skipped), below 0 on error |
| `obn_multi_account_status(buf, size)` | `{"accounts":[{"user_id","started","connected","printers"}]}` |

The library keeps extra accounts in memory only; the app stores them (sealed, see `CloudAccountSet`)
and hands them over again after every start. For each one it runs a cloud MQTT session of its own.
`get_user_print_info` lists their printers after the signed-in account's, named `[label] name`, and
everything for one of those printers (MQTT commands, rename, unbind, print history, camera URL) goes
through its account's session and token. An extra account's connection never reports to
`on_server_connected` and its HTTP errors never reach `on_http_error`, so it can't sign the app out.

`.github/workflows/bambu_network.yml` builds it for Windows x64, Linux x64 and macOS arm64, runs its
tests, and on `main` publishes the files to the `bambu-network-latest` prerelease as
`[lib]bambu_networking_<series>-<platform>.<ext>`, each with a `.sha256` signed by the
`UPDATE_SIGNING_KEY` secret, the key that signs app releases ([updater.md](updater.md)). A platform
whose build did not run keeps the file an earlier run published. The release notes give each file a
line naming the upstream and patch commits it was built from, so a kept file keeps its source link.

## Constraints

- **Clean-room.** No key, certificate or other value taken from Bambu's software is compiled in
  (upstream dropped its embedded key in v0.2.74; the pinned commit must not bring one back). Without a Bambu key the library can't sign commands, and
  Bambu's printers refuse unsigned print commands over the cloud. The app does not work around
  that: a print to a cloud printer goes to Bambu Connect (`PrintJob`, the same hand-off Bambu's
  plug-in gets for an unsigned app). A printer in LAN mode is sent to directly.
- **Honest name.** The library names itself `UnifiedSlicer` to Bambu's servers (`client_name` in
  `obn.conf`), not `BambuStudio`. Bambu's servers turn other names away for the cloud print record
  and the remote camera, so the camera works on the local network only.
- **Not bundled.** No installer carries it; it is downloaded when the user asks for it.
- **Bambu's camera library stays.** Only `bambu_networking` is replaced; `BambuSource` is Bambu's.

## In the app

`DeviceHub/BambuLiveAccounts.{hpp,cpp}`:

- **Install** (Accounts tab, Bambu Lab row, **Keep all live**, shown with two or more accounts):
  explains the trade-offs, downloads this computer's file from the release, checks its `.sha256`
  signature against `RELEASE_PUBLIC_KEY` and the file against that checksum, and saves it in the
  plug-in folder under its own version name, `<series>_allaccounts`, next to Bambu's build. It sets
  `block_cloud = 0` and `client_name` in `<data_dir>/obn.conf` (the library's settings; other lines
  are kept), selects that version and hot-reloads the plug-in. Each library keeps its own sign-in,
  so the account that was active is signed in to the new one with its saved sign-in. If the library
  does not load, Bambu's is loaded again.
- **Switch back** (**Use Bambu plug-in**): selects Bambu's series again and hot-reloads, or runs
  Bambu's installer when its file is gone.
- `loaded()`: the loaded library exports `obn_multi_account_set`. The Bambu provider's
  `accounts_at_once()` and `opens_any_account()` follow it.
- `sync()` hands the saved Bambu accounts that are on, with their tokens and own names, to the library
  whenever the Bambu cloud connects (`GUI_App`'s server-connected handler) and whenever the saved
  accounts change (the `CloudAccountSet` `changed` hook), then refreshes the printer list. Tokens the
  Device tab refreshes reach the library the same way.
- The Device tab gets every account's printers in the signed-in account's list. `OtherAccountPrinters::merge`
  tags each with the account whose own list has it, and uses that list's name (without the label).

The selected version is an ordinary custom plug-in version, so Preferences lists it as well. The
library reports the series this build calls (`02.08.04`), so the plug-in update prompt stays away
while it is selected. When the app moves to a new plug-in series, `upstream.env` must move with it:
the app downloads only the file named for its own series.

The Orca Cloud plugins that do the same job ("Bambu Multi Account" and "Open Bambu Networking") are
not loaded (`is_built_in_plugin_name` in `plugin/PluginFsUtils.cpp`). Loaded beside this, they would
add a second accounts page next to the Accounts tab and swap the network library under it. The
Plugins dialog still lists them, with the reason, so they can be uninstalled.
