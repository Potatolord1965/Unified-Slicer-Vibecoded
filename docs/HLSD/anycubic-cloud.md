# Anycubic hand-off

Anycubic's Wi-Fi resin printers (Photon M3 Premium, Mono M5, M5s, M5s Pro, M7 Pro, M7 Max, Mono 4 Ultra,
P1, P1 Max) accept prints only from Anycubic Cloud: they have no protocol on the local network, and
Anycubic publishes no API for other software. Unified Slicer does not talk to Anycubic Cloud. It saves
the sliced file and hands the print to Anycubic's own tools, the way a Formlabs printer hands its print
to PreForm.

## Pieces

| Code | Role |
|------|------|
| `Utils/AnycubicHandoff` | The print host for host type `anycubic_cloud`: copies the sliced file to the download folder and opens the hand-off dialog. Finds an installed Photon Workshop. |
| `GUI/AnycubicHandoffDialog` | Says where the file is and how to print it, with buttons for the next step. |

## Printing

The Wi-Fi resin printer profiles set `host_type` to `anycubic_cloud`, so the Print button, labelled
"Export for Anycubic", appears without a connection, and there is no send dialog. The file is exported in
the printer's own format (`sla_archive_format`) through the upload queue, as for any print host, and
`AnycubicHandoff::upload` then:

1. copies it to the download folder set in Preferences (`download_path`), or a temporary folder when that
   folder is missing, numbering the name ("name (2).pm7") rather than overwriting a file there;
2. opens the dialog on the UI thread.

The dialog says the file is saved, shows its path, and asks the user to upload it in Anycubic's app or on
the Anycubic Cloud website. Its buttons:

- **Open Anycubic Cloud** opens `https://cloud-universe.anycubic.com/file` in the default browser.
- **Show file** shows the file in the file manager.
- **Open in Photon Workshop**, for resin files on Windows and macOS when Anycubic Photon Workshop is in its
  default install location (`%ProgramFiles%\AnycubicPhotonWorkshop\AnycubicPhotonWorkshop.exe`, or
  `AnycubicPhotonWorkshop.app` in `/Applications` or `~/Applications`), opens the file in it.

FDM printers given this host type get the same dialog, without Photon Workshop.

## Constraints

- The host type keeps its stored value `anycubic_cloud` so that profiles, physical printers and project
  files written by earlier versions still load; its label is still "Anycubic Cloud", where the print goes.
- The app makes no network request to Anycubic. Sign-ins saved by versions that did
  (`anycubic_cloud.json`, `cloud_accounts/anycubic.bin` in the data folder) are deleted at startup.
- The printer address of such a physical printer is not used.
