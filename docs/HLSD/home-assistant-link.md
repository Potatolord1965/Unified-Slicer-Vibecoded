# Home Assistant printer link

`plugins/printer-link` is a Unified Slicer plugin and a service. The service shows the printers of the
Device tab in Home Assistant, so dashboards, automations and voice assistants can use them. It runs on an
always-on Linux machine, because the slicer runs only while someone uses it; the plugin installs it there
and hands it printers and accounts. The service reads printers with the Android app's `core` module, so it
covers what that app covers: Bambu Lab, Elegoo, Creality and Markforged accounts, and printers added
by address. Anycubic and UltiMaker have no client in `core` and are not shown.

It is its own Gradle build outside `companion-android`, and has its own releases, because every change under
`companion-android` publishes a new phone app.

```
printer clouds, LAN printers  <-- core (PrinterHub) -- service -- MQTT broker -- Home Assistant
```

## What Home Assistant gets

Entities are created through MQTT discovery. Each printer is a device with its status, progress, time
left, layer, file and temperatures, and Pause and Resume buttons where the link can send them. **Print
status** is one sentence meant to be read aloud. A "3D printers" device has a summary of all printers
and the last connection problem.

| Topic | Use |
|---|---|
| `unified_slicer/status` | `online` / `offline` (last will), the availability of every entity |
| `unified_slicer/printer/<id>/state` | a printer's status as JSON, retained |
| `unified_slicer/printer/<id>/set` | `pause` or `resume` |
| `unified_slicer/command` | `{"action":"pause","printer":"name or empty"}`: the one printer it fits, else an announcement says why not |
| `unified_slicer/summary` | the summary and connection problem |
| `unified_slicer/announce` | sentences to read out: a print finished, failed or paused, or a command failed |

`deploy/printers-blueprint.yaml` is an automation blueprint that answers questions and commands by voice
and reads the announcements out.

There is no stop: a misheard sentence must not be able to end a print. Retained commands are ignored,
so an old one can't act after a restart.

## Accounts

A plugin can't read the slicer's account tokens, so accounts come from the slicer's QR code
([phone-sign-in.md](phone-sign-in.md)): the user pastes a picture of it into the plugin's window, the plugin
sends it over SSH to a drop folder, and the service fetches the accounts like a phone does. Nothing listens on the network for setup, and a
dropped file is deleted as soon as it is read. Accounts are kept in a file only the service's user can read.

A printer on both an account and the local network is one printer, matched by serial number; the network
wins while it can be read. Elegoo replaces a sign-in each time it is renewed, so a copy on a service
that runs all day would sign the computer out. An Elegoo account is therefore dropped once every printer
on it is read over the network. Elegoo's cloud takes commands only through the Agora library, so printers
read from it can't be paused.

Printers are read every 15 seconds while one has a job and every minute otherwise, and again before a
command. Status of an account that has failed for three minutes is shown as unknown.

## The plugin

The plugin only runs `ssh`. Its background command is always the same, `python3 -`, and the program and its
data go over standard input: no password or code is on a command line, and the slicer's permission for that
exact command covers every step. Programs start on the slicer's UI thread, the only place where
the slicer can ask for a permission, and are waited for on another thread.

`install.sh` needs the server's password, so it runs in a console window of its own; the plugin never sees
the password. It sets up Java, a Mosquitto broker that only the machine itself and Home Assistant can
reach, and the service, and can be run again to update.

`./gradlew wheel` packs the plugin with the service inside. Releases are tagged `printer-link-<version>`, which
the slicer's updater ignores.
