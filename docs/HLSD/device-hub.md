# Device hub (multi-service Device tab)

The Device tab shows every printer the user can reach, across several printer cloud services, each
with its own account. A rail of buttons on the left switches between pages; the page on the right
shows the selected one.

```
+-------------+--------------------------------------------+
| All printers|                                            |
|             |   page of the selected rail entry,         |
| Bambu Lab   |   or of the printer opened from it         |
| Elegoo      |                                            |
| Creality    |                                            |
| Anycubic    |                                            |
| UltiMaker   |                                            |
| Markforged  |                                            |
| USB & LAN   |                                            |
+-------------+--------------------------------------------+
```

Code: `src/slic3r/GUI/DeviceHub/`.

## Rail entries

- **All printers**: the printers of every provider, with their service.
- **One entry per cloud provider**, in `order()`.

On start the hub opens the page of the provider whose `handles_printer_preset()` accepts the
selected preset, else All printers. A later preset change leaves the page in view alone.

## Printer pages

Two pages show one printer and have no rail button: they open only from that printer.

- **Printer**: the native device page (`MonitorPanel`), driven by the live printer agent, so any
  service's printer can be monitored whatever printer preset is selected. A service's
  `open_printer()` and `MainFrame::jump_to_monitor()` open it.
- **Web UI**: the printer's own web interface (`PrinterWebView`), for printers that have one.
  `MainFrame::open_printer_web_ui()` opens it.

`MainFrame` creates both as `LazyPage`s whose parent is the hub's book, and
`MainFrame::show_device()` tells the hub whether the selected preset has a Web UI
(`DeviceHubPanel::show_printer_pages`). While a printer page shows, the rail button of the page it
was opened from stays lit; clicking it goes back to the printers.

## List and card views

A printer page lists its printers as rows (double-click to open) or as cards (click to open). The
button in the page header switches, and the choice is the app setting `device_hub_view` (`list`, the
default, or `cards`) for every page. A card shows the printer's picture, name, model, serial,
service (on All printers), a Details button, the job's progress, and its status. The picture is
`CloudPrinter::image` (a bitmap in `resources/images`, e.g. Bambu's `printer_preview_<model id>`),
else the cover picture of the vendor profile named like the service whose model name matches,
else a placeholder. The cards are rebuilt only when a printer changes, since the page refreshes
every few seconds. Cards widen evenly so that a full row spans the page; the cards of a shorter last
row keep that width.

### Pinned and hidden printers

On All printers, the "…" button of a card, or a right-click on a card or row, pins a printer to the
top or hides it. While any printer is hidden, a header button says how many and shows them (last,
marked as hidden) so they can be brought back. A service's own page always lists all its printers.
A pinned
printer's card is two columns wide with a bigger picture and text, and the other cards fill the
places left beside it (`place_cards()`). The choice is kept in the app config section `device_hub_printers`, by service and printer id; an
Elegoo printer is kept by serial number once that is known, and by address before, so its mark holds
whether an account, the local network or a preset on USB & LAN lists it (`PrinterMarks.hpp`).

### Page background

The hub's containers paint their own background (`paint_hub_background()`) from the theme's page
colour. On Windows an area left to the system can be erased with wxWidgets' dark window colour
(#202020) instead of the colour set on the window, which shows as a second colour around the
page's children. A page with containers of its own calls it on them.

The Multi-device tab still follows the selected preset, as before. There is no Calibration tab;
calibration runs from the Calibration menu.

## Monitoring any printer

The Printer page shows the machines of the live printer agent, which normally is the selected
preset's. Opening a printer from a service list calls `GUI_App::monitor_printer(agent_id, dev_id)`:
it makes that printer's agent live without touching the preset, starts its discovery (and for
Bambu fetches the account's machine list), opens the Printer page and selects the printer once the
agent knows it. The swap is remembered as an override, so `get_printer_cloud_provider()` answers
for the live agent and a late plug-in load does not swap it back.

Printing goes through the preset's agent: the Plater's print and send actions call
`restore_preset_printer_agent()` first, and any printer preset change ends the override too.

## Provider interface

`CloudPrinterProvider` (`CloudPrinterProvider.hpp`) is what a service implements to get a rail
button:

| Method | Purpose |
|---|---|
| `id()`, `display_name()`, `order()` | Rail key, label, position. |
| `brand_colour()` | Accent of the selected rail button and the page's primary button. The accent follows the printer in view, not the selected printer preset: on the Printer and Web UI pages it is the brand of the service the printer was opened from (the preset's vendor when opened from Prepare or a print dialog), and All printers, which shows every brand, is neutral. While the Device tab shows, the whole app takes that accent (`GUI_App::set_device_accent()`); other tabs go back to the preset's brand. |
| `is_available()`, `unavailable_reason()`, `install_or_enable()` | The service can't be used at all (plug-in missing); the page says why and offers an Install button. |
| `is_logged_in()`, `account_name()`, `login(parent)`, `logout()` | The service's own account, independent of the others. |
| `m_account_set` (with `accounts()`, `add_account()`, `switch_account()`, `sign_out(key)`, `use_account_of()`), `accounts_at_once()` | Several accounts of the service at once; `login()`/`logout()` then act on the active one. With `accounts_at_once()` the send dialog prints with every account without switching. See [accounts-tab.md](accounts-tab.md#several-accounts-of-one-service). A printer's `account_key`/`account_label` say which account lists it. |
| `has_account()` | False for an entry with no account: the page shows `account_name()` as its subtitle and the primary button runs `login()` as "Add printer". |
| `refresh_printers(done)` | The printers to list. `done` may run on any thread. |
| `create_page(parent)` | Optional page of the provider's own instead of the generic one. |
| `open_printer(parent, id)` | Double-click in the list, or click on a card. |
| `handles_printer_preset(config)`, `can_print()`, `show_print_dialog(parent, request)` | Printing to the service from the Plater with its own send dialog. |

`CloudPrinterProviders` is the registry. `register_builtin()`
(`CloudPrinterProviderList.cpp`) adds the built-in providers, one line each.
A provider calls `CloudPrinterProviders::notify_changed(id)` from any thread when its login state or
printers change; the hub refreshes the page that shows it. The generic page also polls every 5 s
while it is on screen, and does nothing while hidden, so a service's discovery starts only when the
user looks at it.

## Built-in providers

- `BambuCloudProvider` (`bbl`): the Bambu network plug-in's account (`GUI_App::request_login` /
  `request_user_logout` with `BBL_CLOUD_PROVIDER`) and the `DeviceManager`'s cloud and LAN machines.
  Opening a printer monitors it on the Printer page. Unavailable until the plug-in is installed.
  The device manager keeps an account machine list only for the live agent's account, so the
  provider also fetches the account's list itself (`get_user_print_info` on the Bambu cloud agent,
  at most every 30 s while the page is watched) and merges it with the device manager's machines.
  A printer is online when it is reporting over MQTT, online in the account list, or announced on
  the LAN in the last 60 s; LAN printers remembered from an earlier session count as not seen until
  they announce themselves. Its status is the live report, else the account's job state, else
  "Online"; never "Idle" without a report saying so.
  Bambu Cloud is built in: `AppConfig::get_cloud_providers()` always includes `bbl`, so its account
  shows on the Home page next to Orca's and Preferences has no switch for it.
- `PrinterAgentCloudProvider(provider_id, name, order, agent_id, cloud_provider)`: a service whose
  printers come from a printer agent, built in or a Python plug-in. It builds a private agent
  instance straight from the registered factory (never the cached instance the app drives, whose
  discovery callback it would steal), sets `set_on_ssdp_msg_fn`, and calls
  `start_discovery(true, false)`. It never connects. Each announcement is the agent's ssdp JSON:
  `dev_id`, `dev_name`, `dev_type`, plus the optional `online` (bool), `status` (short text) and
  `progress` (0-100). Opening a printer monitors it with that agent on the Printer page. The account goes through `GUI_App` when an `ICloudServiceAgent` runs for
  `cloud_provider`; otherwise the provider counts as signed in once a device is announced.
  Used for Elegoo (`elegoo_cc2`, account `elegoo`) and Creality (`creality_cloud`, account
  `creality`).
- `AnycubicProvider` (`anycubic`): the printers of the signed-in Anycubic Cloud accounts, with each
  account's own token. Opening one shows its status page. See [anycubic-cloud.md](anycubic-cloud.md).
- `UltimakerProvider` (`ultimaker`): UltiMaker printers on the local network (printer presets with an
  UltiMaker print host and printers found over mDNS) and the printers of the Digital Factory
  workspace of the saved API token. Opening one shows its status page. See [ultimaker.md](ultimaker.md).
- `MarkforgedCloudProvider` (`markforged`, agent `markforged_eiger`): Eiger uses API key pairs, so
  Log in asks for the access and secret key and merges them into the agent's settings file
  `<data_dir>/markforged/settings.json`.

A provider whose agent is not registered (plug-in not installed or turned off) shows as unavailable
rather than disappearing, so the rail stays the same from one start to the next.
- `LocalPrintersProvider` (`local`, "USB & LAN", last on the rail): printers that belong to none of
  the services. It lists visible printer presets with a `print_host` (OctoPrint, Moonraker,
  PrusaLink, Duet, ...) that no other provider's `handles_printer_preset()` claims, with Online or
  Offline from a TCP connect to the host (on a worker thread, one probe run at a time), and USB
  serial devices (`scan_serial_ports_extended()`, ports with a USB VID/PID). There is no account:
  "Add printer" opens the Connection dialog (`PhysicalPrinterDialog`) for the selected preset.
  Opening a network printer selects its preset and opens its Web UI page; the app can't print over
  USB, so opening a USB device explains the alternatives. Presets at the same host and port are
  one printer and are listed once (as the selected preset when it is one of them).

### One entry per Elegoo printer

A CC2 set up by address and also bound to an Elegoo account is the same printer under two keys:
the address (the LAN agent's `cc2-<host>`, a preset's `print_host`) and the account's serial number.
`ElegooCC2LanPrinterAgent::lan_serial()` asks the printer at an address for its serial
(`GET /system/info`) and remembers it per host. The serials are kept in the app config section
`elegoo_lan_serials`, so a printer that is off, or refuses the access code, still matches; one is
forgotten when another device answers at its address. `ElegooCloudProvider` records the serials of every
signed-in account's printers (`account_serials()`) and tells `local` when they change. With those:

- the Elegoo page drops a LAN entry whose serial any signed-in account lists (the account entry
  stays), and lists a printer known at two addresses once, at the selected preset's
  (`list_once()`); addresses no preset has any more are left out;
- USB & LAN leaves out an Elegoo FDM preset whose printer is on an account, as its header says
  ("not on a cloud account"); it asks the Elegoo provider for the accounts first if nothing has;
- USB & LAN also leaves out the printer the Elegoo page lists by its address (`lan_hosts()`), so a
  signed-out or not yet bound printer shows once too;
- the Elegoo send dialog lists that printer once, under the account, with a "Send over" choice
  (Elegoo cloud or Local network) in place of a separate LAN entry. It is marked offline, and can't
  be sent to, only when the cloud says so and it does not answer on the local network.

The LAN agent announces the selected preset's address without contacting it, and only for a preset set
up as an Elegoo FDM printer. The Online or Offline of that entry comes from the provider's own TCP
probe on a worker thread, "Unknown" until the first one ends.

## Turning a service off

A service's owner can object to the app using its cloud. `service-status.json` at the root of this
repository's `main` branch turns a service off in apps already installed, without a release:

```json
{"off": {"creality": true, "snapmaker": "1.6.0"}}
```

Keys are provider ids (`elegoo`, `creality`, `snapmaker`, `ultimaker`, `markforged`, `anycubic`). `true` turns the
service off in every version, a version in the versions before it. The file can only turn services off.

`CloudServiceStatus` (`src/slic3r/Utils/`) reads it once per start (not in stealth mode) and keeps the
file in the app config (`cloud_services_off`), so a failed check changes nothing and an update that
turns a service on again takes effect at once. While a service
is off, its client answers every cloud request with a message instead of sending it, and signing in
shows the same message. Saved sign-ins stay, and printing over the local network still works.
A messaging session opened before the check ended lasts until the app closes.

Bambu Lab is not covered: its cloud traffic goes through the network plug-in, not a client of ours.
