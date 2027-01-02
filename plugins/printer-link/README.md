# Printers in Home Assistant

A Unified Slicer plugin that shows the Device tab's printers in Home Assistant, with voice commands.
It installs a small service on an always-on Ubuntu machine, so it works while the slicer is closed.
Design: [docs/HLSD/home-assistant-link.md](../../docs/HLSD/home-assistant-link.md).

## Use

1. Download the `.whl` from the newest `printer-link-…` release.
2. In Unified Slicer, open **Plugins > Install > Install local plugin** and choose it.
3. Turn it on, run **Printers in Home Assistant**, and follow the window from top to bottom.

You need an SSH key that signs in to the server, and that user must be allowed to use `sudo`.

## Build

```bash
./gradlew test wheel            # build/dist/unified_printer_link-<version>-py3-none-any.whl
python3 -m unittest test_plugin
```

## Release

Set `__version__` in `unified_printer_link/__init__.py`, then publish the wheel as a prerelease tagged
`printer-link-<version>`. Never use a plain version number as the tag: the slicer's updater looks for those.
