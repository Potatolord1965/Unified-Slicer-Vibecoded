<div align="center">

<img alt="Unified Slicer logo" src="resources/images/OrcaSlicer.png" width="15%" height="15%">

# Unified Slicer

One slicer for every printer on the bench: filament printers from Bambu Lab, Elegoo, Creality,
Snapmaker, UltiMaker and Markforged, resin printers from Elegoo, Anycubic, Creality, Phrozen and
Formlabs, and any Klipper, OctoPrint or custom machine, plus non-planar printing.

**[Download the latest release](https://github.com/Potatolord1965/Unified-Slicer-Vibecoded/releases/latest)**

</div>

Unified Slicer is a modified version of [OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer) 2.5.4,
changed in 2026 by the Unified Slicer contributors. It
keeps everything OrcaSlicer does and adds the parts that normally need a separate vendor app:
printing to each brand's printers, a Device tab that switches between their clouds, resin (MSLA)
slicing, non-planar slicing from [Unlayered Slicer](https://github.com/Unlayered3D/Unlayered-Slicer),
and filament tracking.

> Unified Slicer is unofficial free software, provided as is, with no warranty. It is not affiliated
> with or endorsed by OrcaSlicer, Unlayered or any printer maker or software vendor it works with;
> their names and trademarks belong to their owners. Vendor cloud features are unofficial and used at
> your own risk. See [PRIVACY.md](PRIVACY.md) for what the app sends and where.

## What it adds to OrcaSlicer

| Area | What you get |
| --- | --- |
| **Elegoo** | Centauri Carbon 2 printing over the local network and through the Elegoo cloud. Live status in the Device tab, plus an ElegooSlicer-style send dialog with filament (Canvas) mapping. |
| **Bambu Lab** | OrcaSlicer's Bambu support. Bambu Lab's network plug-in only sends prints from apps Bambu has signed, so cloud prints open in Bambu Connect. |
| **Creality** | Creality Print-style send dialog for LAN printers (CFS mapping), Creality Cloud printing, and Creality K-series profiles. |
| **Snapmaker** | U1 printing over the local network and through Snapmaker's cloud, plus a Snapmaker Space home tab. |
| **UltiMaker** | Printing to UltiMaker printers over the local network, through Digital Factory, and to MakerBot printers. |
| **Markforged** | Profiles for Mark Two, Onyx One/Pro, X3/X5/X7, FX10 and FX20. Printers and job progress from Eiger in the Device tab. Print sends the plate to Eiger, which slices it and starts or queues it. |
| **Resin printing** | MSLA slicing with editable supports, hollowing (with an infill lattice), drain holes, variable layer height, an exposure test, and resin profiles from each brand's own settings. Writes Chitubox `.ctb` (including encrypted), Elegoo `.goo`, Anycubic Photon files (`.pwmx`, `.pm4n`, `.pm7` and others), Creality Halot `.cxdlp`, and `.sl1`. Sends to Elegoo resin printers (SDCP) and Creality Halot printers over the network. Anycubic Wi-Fi printers print through Anycubic Cloud. Formlabs Form 4 jobs open in PreForm. Imports Lychee and Chitubox profiles. |
| **Device tab** | One tab for all your printers. A button rail on the side switches between Bambu, Elegoo, Creality, Snapmaker, UltiMaker and Markforged clouds. |
| **Accounts tab** | Every sign-in in one list, with several accounts per service signed in at once. |
| **Model browser** | Home-screen tabs to browse and import `.3mf` files from Unlayered Universe, MakerWorld, Elegoo's model site (Nexprint) and Thingiverse. |
| **Projects** | Home-screen list of all your projects with card and list views, sorting, rename and move. |
| **Preset import** | File > Import presets from Bambu Studio, PrusaSlicer, SuperSlicer, Creality Print, ElegooSlicer, QIDI Studio, Snapmaker Orca, Anycubic Slicer Next, Unlayered Slicer and OrcaSlicer, and an offer to do it on first run. |
| **Updates** | Checks GitHub for a new release at start and, on Windows, installs it on exit. Packages are signed, and the app refuses one whose signature doesn't match. |
| **Phone apps** | "Unified Monitor" for Android (`companion-android/`) and iOS (`companion-ios/`): printer status, camera, controls and sending, with QR sign-in from the Accounts tab. |
| **Non-planar printing** | Unlayered's cut-plane multiplanar slicing, curved top layers and hotend collision checks. Off by default, so planar G-code is unchanged. |
| **Filament tracking** | Spool inventory (brand, material, colour, grams left, cost) that subtracts the grams each print uses. |

Each vendor's print dialog follows that vendor's own app, so sending a job feels the same as it
does in ElegooSlicer, Creality Print or Eiger.

### Markforged limits

Markforged printers only run jobs that Eiger, Markforged's closed slicer, has sliced. Unified Slicer
works through Eiger's public API:

- The G-code this slicer makes is only a preview and an estimate. Eiger does the real slicing with
  your Eiger settings preset.
- Pause, stop, temperatures and continuous-fiber placement are not in the API. Use Eiger for those.
- You need API keys from your Eiger organization admin (Settings › API Keys). API access depends
  on your Markforged subscription.

## Branches

- `main`: the app. Feature branches merge here and releases are built from it. Upstream OrcaSlicer
  releases are merged into it too.

## Building

Unified Slicer builds exactly like OrcaSlicer. For full instructions, see the
[OrcaSlicer build guide](https://www.orcaslicer.com/wiki/how_to_build).

```bash
# Windows (Visual Studio 2022 Build Tools, CMake, Strawberry Perl; about 30 GB free, 1 hour)
build_win.bat

# Linux
./build_linux.sh -dsi

# macOS
./build_release_macos.sh
```

Run the tests with `cd build && ctest -C Release --output-on-failure`.

### Built-in printer links and tools

All of these are part of the app; nothing is installed as a plugin:

| Feature | Where |
| --- | --- |
| Centauri Carbon 2 over your network: Device tab status and printing | `src/slic3r/Utils/ElegooCC2LanPrinterAgent.*` |
| Centauri Carbon 2 through the Elegoo cloud | `src/slic3r/Utils/ElegooCloud.*` |
| Markforged printers through Eiger | `src/slic3r/Utils/MarkforgedEiger*.*` |
| Filaments tab: spool inventory and usage, like Bambu Studio's Filament Manager | `src/slic3r/Utils/FilamentTracker.*`, `src/slic3r/GUI/FilamentManagerPanel.*` |

## Credits

- [OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer) by SoftFever and contributors, which builds on
  [Bambu Studio](https://github.com/bambulab/BambuStudio), [PrusaSlicer](https://github.com/prusa3d/PrusaSlicer)
  and [Slic3r](https://github.com/Slic3r/Slic3r).
- [Unlayered Slicer](https://github.com/Unlayered3D/Unlayered-Slicer) for the non-planar slicing engine.
- [ElegooSlicer](https://github.com/ELEGOO-3D/ElegooSlicer) and Elegoo's open-source elegoo-link SDK
  for how Elegoo printers and the Elegoo cloud talk.
- [hass-anycubic_cloud](https://github.com/WaresWichall/hass-anycubic_cloud) (Copyright (c) WaresWichall
  and contributors, GPL-3.0) for the Anycubic Cloud calls and request signing.
- Resin printing builds on the documented formats and protocols of other open-source projects:
  [UVtools](https://github.com/sn4k3/UVtools) (AGPL-3.0) for the resin file formats,
  [mslicer](https://github.com/connorslade/mslicer) (GPL-3.0) and
  [cassini](https://github.com/vvuk/cassini) (Copyright (c) 2023 Vladimir Vukicevic, MIT) for SDCP V1, and
  [HalotMageProSharp](https://github.com/mrtska/HalotMageProSharp) (Copyright (c) 2024 mrtska, MIT) for
  Creality HALOT printers. The Lychee profile import follows the importer in
  [breadslicer](https://github.com/breadslicer-app/breadslicer) (Copyright 2026 SynrgStudio, Apache-2.0).
- [Cloud Uploader for Creality](https://github.com/itsJaCaL/orca-plugins) by JaCaL (GPL-3.0), an OrcaSlicer
  plugin, for signing in to Creality Cloud on Creality's own page in the browser.
- [open-bamboo-networking](https://github.com/ClusterM/open-bamboo-networking) (AGPL-3.0), built from
  the [persano fork](https://github.com/persano/open-bamboo-networking), for the open Bambu networking
  plug-in.

## License

- The Android companion app in `companion-android/` is under the same license, with one added
  permission to use the Agora RTM SDK (see `companion-android/LICENSE-EXCEPTION`).
- Unified Slicer, like OrcaSlicer, is licensed under the **GNU Affero General Public License,
  version 3**. If you use any part of it, even behind a web server, your software must be released
  under the same license.
- The pressure advance calibration pattern is adapted from Andrew Ellis' generator (GPL-3.0), which
  is itself adapted from Sineos' generator for Marlin (GPL-3.0).
- The **Bambu networking plugin** and Elegoo's cloud messaging library (Agora RTM) are non-free.
  They are not bundled: they are downloaded at runtime, only when you use those printers.
