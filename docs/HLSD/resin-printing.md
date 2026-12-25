# Resin printing

Unified Slicer slices for resin (MSLA/SLA) printers with the SLA engine inherited from
PrusaSlicer (`src/libslic3r/SLA*`, `SLAPrint`). The engine was compiled in Orca but had no UI or
profiles; this document describes how it is wired into the app.

## Technology switch

`printer_technology` (`ptFFF` / `ptSLA`) on the selected printer preset decides the mode. Resin
printers sit in the same printer list as FDM printers. Selecting one goes through
`Tab::select_preset` → `MainFrame::technology_changed()`, which:

- rebuilds both `ParamsPanel`s, so the Process tab becomes `TabSLAPrint` and the material tab
  becomes `TabSLAMaterial` (`ParamsPanel::refresh_tabs` hides the tabs of the other technology and
  releases the shown tab's page, because tabs share one page view);
- swaps the sidebar's filament section for a single Resin combo
  (`Sidebar::update_printer_technology`);
- resets the print button to the actions the technology offers (resin: export only).

`GUI_App::load_current_presets` calls `MainFrame::technology_changed()` too when the technology it loads
differs from the plater's, because the setup wizard, preset import and project loading select a printer
without going through `Tab::select_preset`.

`TabPrinter` keeps two page sets (`m_pages_fff`, `m_pages_sla`) and swaps them in `update_pages`.

## Presets

`PresetBundle` holds `sla_prints` and `sla_materials` next to the FFF collections. Vendor bundles
list them under `sla_print_list` and `sla_material_list`; the subfiles live in
`<vendor>/sla_print/` and `<vendor>/sla_material/`. The vendor cache stores them too
(`PresetCacheFormat`).

The printers collection has two defaults: index 0 is the FFF "Default Printer", index 1 the
"- default SLA -" printer. The SLA default carries the FFF printer keys as well, because much of
the plater reads printer keys such as `nozzle_diameter` whatever the technology. For the same
reason `full_sla_config()` applies the printer first, then the resin print and material, so FFF
defaults on the printer never override resin print keys such as `filename_format`.

The selected resin print and material are stored per printer in AppConfig, like the FFF process and
filaments (`PRESET_SLA_PRINT_NAME`, `PRESET_SLA_MATERIALS_NAME`).

The setup wizard has no resin material page. `PresetBundle::load_installed_sla_materials` marks every
system resin compatible with an installed resin printer as installed on each load, so a resin printer
added later lists its resins too, and the resin combo has no "Add/Remove materials" entry.

`TabPrinter::on_preset_loaded` does nothing for a resin printer: it rebuilds the FFF extruder pages,
which are not shown, and running it over the resin pages corrupts the tab's page list.

Resin printer presets are named `<model> resin` so they do not collide with the machine-model
name, which the profile tool requires to be unique.

A resin machine model carries `"machine_tech": "SLA"`. The setup wizard passes it to the printer
page as `technology`, which labels the card "Resin printer" instead of listing nozzles and lets a
search for "resin" find every resin printer.

### Resin profiles from Lychee and CHITUBOX

File > Import > Import Resin Profiles from Lychee or CHITUBOX reads exported profiles
(`ResinProfiles` in `ResinProfileImport.cpp`; the GUI is `ResinProfileImportDialog.cpp`) and saves
each resin as a user resin profile on top of the selected resin, so it keeps that resin's printer and
print compatibility. A resin printer has to be selected. Only the keys the resin profile has are set
(exposure, bottom layers, the two motion stages, the waits, density, scale compensation); what the
source turns on with no place here (transition layers, light power, tilting vats, per-bottom waits...)
is listed to the person after the import, by the source's own key names.

- CHITUBOX `.cfgx` is JSON: the printer under `printerinfo`, each resin a `slice` of a `material`,
  every value under `currentvalue`, stored as single precision floats (read back as the shortest
  decimal of that float). Speeds are mm/min. Wait mode 1 maps the three rest times to the three
  waits; otherwise the light-off delay counts the moves too, as our CTB writer counts it, so the
  wait before exposure is the delay less the time the plate moves (`motion_time_s`).
- Lychee `.lyr` (resins) and `.lyp` (printers with their resins) are MessagePack with every byte
  raised by a fixed 36-byte key. Numbers are `{value, unit}`; a unit not known here leaves the
  setting out rather than guess. With Two Step Motion Control the second distance adds to the first,
  and the slower of the two retract speeds is used near the film. This layout follows the Lychee
  importer of [breadslicer](https://github.com/breadslicer-app/breadslicer)
  (`libs/print-profiles/src/import/lychee.rs`, Copyright 2026 SynrgStudio, Apache-2.0) and has not
  been checked against a file Lychee wrote.

## Preview

A resin print has no G-code. `Preview::load_print_as_sla` loads the object, support and pad shells
(`GLCanvas3D::load_sla_preview`) and feeds the layer slider the heights of the sliced layers. Moving the
slider sets two clipping planes; the shells are cut there and `_render_sla_slices` draws the cut faces.
The slider runs without extruder or color-change features.
The top cut also shows resin that is still trapped at that layer in red and, with supports off, areas
that rest on nothing in yellow (from `SLAPrintObject::get_trapped_slices` and `get_island_slices`).

## Trapped resin, drain holes and islands

A layer is cured against the screen, so liquid resin in a hole of the layer reaches the vat only
through the layers already printed. `sla::find_trapped_volumes` (`SLA/TrappedVolumes.cpp`) walks the
model slices from the build plate up: a hole is trapped when the layer below is solid or trapped all
across it (on the first layer when it rests on the build plate or the pad). Trapped holes that overlap
from layer to layer form one volume. A volume that resin can leave upwards is a suction cup: it pulls
on the print at every lift while its open side faces the screen. One closed above too is a sealed
hollow, which also keeps uncured resin inside. Volumes under 10 mm³ are ignored.

The slice step (`SLAPrint::Steps::find_trapped_resin`) runs this after slicing and warns per object
with the total volume of each kind. With `hollowing_drain_holes`, `sla::place_drain_holes` adds one
hole of `hollowing_hole_diameter` per volume at its lowest layer: straight down through the floor when
supports lift the model, otherwise sideways through the thinnest wall (at most 10 mm) that opens to
the outside, just above the volume's floor. A second round drains volumes that a first-round hole
opened into. The holes, and any drain holes stored on the model object (PrusaSlicer 3MF files), are
cut from the slices with `sla::cut_drainholes`, and drilled with CGAL into a copy of the mesh
(`SLAPrintObject::m_drilled_mesh`), which `get_mesh_to_print` returns once the slice step is done, so the
preview and the supports see the holes. If the boolean fails only the slices have the holes. Support
points within 1 mm of a hole, and on the surface of a hollowed model's interior, are removed: supports
there would plug the holes or be sealed in.
With `hollowing_fill_pockets`, what is still trapped after the holes, however small, is added to the
slices (`sla::fill_trapped_volumes`) and cures solid; a suction cup then prints as a solid block. Only
what stays trapped is warned about and shown.

The plater gives the `SLAPrint` a status callback that forwards only its warnings (the plates' callback
reaches the FFF prints only), so these warnings show as slicing notifications.

Hollowing subtracts the interior's slices from the model's slices. `drill_holes` only prepares the
meshes: the solid mesh to slice, and for the view and supports the mesh with the interior's surface.

With `hollowing_infill`, the slice step adds a lattice back into the hollow, as Lychee and CHITUBOX do, to
hold up the walls and the hollow's ceiling. `sla::interior_lattice` builds each layer of it from the
interior's slice: a square column of `hollowing_infill_thickness` at every node of an XY grid of
`hollowing_infill_spacing`, and on the layers within half a strut of a multiple of the spacing in Z, beams
along X and Y through the nodes. It is a 2D construction per layer rather than a mesh, so it costs no
boolean and is not in the view mesh, so the preview, which cuts that mesh, does not show it; the exported layers do. The grid is fixed in the object's
mesh coordinates, so it does not move when the object does. The lattice is clipped to the interior grown
by 0.05 mm, so it fuses with the walls (at least 1 mm thick) without reaching outside. Every cell opens to
its neighbours, so the hollow stays one pocket: the trapped resin check, the drain holes and filling see
it as before, and the drain holes are cut through the struts too.

With supports off, `sla::find_islands` marks the areas of a layer that share no area with the layer
below; they would print in mid-air, and the slice step warns about them.

Light bleeds past the edges of each exposed area, so parts that come within 0.5 mm of each other on
a layer cure into one. After the slices are merged, `SLAPrint::Steps::warn_close_parts` grows each
object copy's model, support and pad slices by that gap layer by layer, and warns once for each pair
of copies that overlaps, naming the lowest such layer.

A resin print has no G-code legend either. After slicing, the preview shows a "Resin print" box, in the FDM legend's place at the top right, with the
print's time, resin volume, weight, cost and layer count (`GLCanvas3D::_render_sla_print_info`). The numbers
come from `sla_print_estimate` (`Format/SLAArchiveFormats.cpp`), the same values the MSLA formats write into
their headers: each layer takes its exposure, the wait before it, and the lift and retract at the profile's
speeds, with the bottom layers using the bottom exposure and lift. Prusa SL1/SL1S printers tilt the vat
instead, so for them the engine's tilt-based estimate is kept. Weight and cost come from the resin's bottle
settings and are left out when those are empty. Motion and bottle settings don't invalidate any step, so
changing them updates the box without slicing again.

## Drain holes by hand

The Drain holes tool (`GLGizmoDrainHoles`, shown on the 3D view's toolbar only for a resin printer) edits
`ModelObject::sla_drain_holes`, the holes the slice step cuts besides the automatic ones. A click on the model
adds a hole where it was clicked, a drag slides it over the surface, a right click or Delete removes it. A hole
is stored as PrusaSlicer stores it, in object coordinates: its position on the surface, its normal pointing into
the model and its depth, at the diameter and depth set in the tool; the slicer starts it
`sla::HoleStickOutLength` outside the surface. Each hole has a cylinder raycaster registered as a gizmo grabber,
so hovering and dragging go through `GLGizmoBase::use_grabbers`. Every change takes one undo snapshot and asks
for a new slice, which `SLAPrint::apply` turns into a new hollowing step because the holes differ.

The tool also sets the object's own hollowing options (`hollowing_enable`, wall thickness, accuracy and closing
distance, written to the object's config like its other settings), and previews the hollow: it runs
`sla::generate_interior` on the instance's mesh with those options, as the slicer's hollowing step does, on a
worker thread, and draws the interior's surface cut by the section plane, with the section of the outer mesh
minus the interior (a `MeshClipper` with a negative mesh) showing the wall left. The preview starts again when
the options or the instance's placement change.

## Orientation

Resin parts print best tilted, which lowers each layer's cross-section and the peel force, while the FFF
orientation lays a part on its largest flat face. For a resin printer, Orient runs PrusaSlicer's SLA rotation
search (`RotoptimizeJob`, method and accuracy from the `sla_auto_rotate` app config section) on the selected
objects, or on the current plate's objects when nothing is selected or the plate menu asks.

## Slicing and export

`BackgroundSlicingProcess` owns one `SLAPrint` for the plater. Plates still carry their FFF
`Print`; `PartPlate::update_slice_context` keeps the technology the plater selected, so a resin
printer always slices through the plater's `SLAPrint`. FFF-only checks in the canvas (filament,
nozzle, wipe tower) are skipped for resin printers.

The plater lays its plates out side by side in one scene, so an instance's position includes its
plate's origin. `BackgroundSlicingProcess::apply` passes the current plate's origin to
`SLAPrint::set_plate_origin`, and the layers are merged and rasterized in the plate's own
coordinates; the PreForm 3MF places the models the same way. A new origin redoes the merged layers.
Slicing all plates slices them one after another through this `SLAPrint`, so only the last plate's
layers stay in memory: another plate is sliced again when it is selected (in Preview) or exported, and exporting or sending always
works on the current plate's layers. The file's thumbnails show the current plate.

`sla_archive_format` on the printer profile names the print file format, and `SLAPrint::apply` creates
the matching `SLAArchive` (`create_sla_archive` in `Format/SLAArchiveFormats.cpp`), which collects the
rasterized layers and writes the file:

| Format | Printers | Writer |
| --- | --- | --- |
| `SL1` (`.sl1`, `.sl1s`) | Prusa SL1/SL1S | `SL1Archive`, a zip of PNG layers |
| `pwmo`, `pwms`, `pwmx`, `pmsq` | Anycubic Photon Mono, Mono SE, Mono X, Mono SQ | `AnycubicSLAArchive` (format version 1), ported from PrusaSlicer |
| `pwma`, `pm3`, `pm3m`, `pwmb`, `pmx2`, `pm3r`, `pm3n`, `px6s`, `pm5`, `pm5s`, `m5sp`, `pm4n` | Anycubic Photon Mono 4K, M3, M3 Max, Mono X 6K and M3 Plus, Mono X2, M3 Premium, Mono 2, Mono X 6Ks, Mono M5, M5s, M5s Pro, Mono 4 | `AnycubicSLAArchive` in file version 516, 517 or 518 (the version UVtools writes for each), after UVtools: adds a gray level table, two-stage lift settings and a machine table, from 517 software and model bounds, and in 518 a sub-layer table and a second preview. The Mono 4 gets 518, the newest version of this layout; UVtools gives it no version of its own |
| `pm4u`, `pm7`, `pm7m`, `pwsz`, `pp1`, `pp1m` | Anycubic Photon Mono 4 Ultra, M7, M7 Max, M7 Pro, P1, P1 Max | `AnycubicZipArchive`, after UVtools' AnycubicZipFile: a zip of JSON machine and resin settings, per-layer settings, print estimates, binary scene and resin volume tables, PNG previews and one pw0Img run-length image per layer, with UVtools' defaults for the values the slicer has no setting for |
| `goo` | Elegoo Mars 4/5, Saturn 3/4 and their Ultra models, Phrozen Sonic Mini 8K S | `ElegooGOOArchive`, from Elegoo's GOO spec (version 3) |
| `cxdlp` | Creality Halot One, Sky, Lite, Sky Plus, Ray, Max | `CrealityCXDLPArchive` (version 3), after UVtools' implementation: big endian, each layer as vertical lines of one gray value, CRC-32 at the end |
| `goo5` | Elegoo Jupiter 2 | `ElegooGOO5Archive`, after UVtools' GooV5File (version 5.1): little endian, the V3 header followed by index tables for layer records, layer images and the resin, each layer cut into two vertical halves of 3-bit gray VUF runs, an MD5 of the file at the end |
| `cxdlpv4` | Creality Halot Mage, Mage Pro, X1 | `CrealityCXDLPv4Archive` (version 4), after UVtools: a CXDLP magic over a Chitubox-like little-endian layout with 7-bit run-length layers (on the X1, whose 15120 x 6230 display UVtools also keys on, rows of 3-bit gray pixel pairs), unencrypted, two-stage motion and waits per layer, CRC-32 (started at 0, not inverted) at the end |
| `ctb` | Phrozen Sonic Mini 4K, Sonic 4K, Sonic Mighty 4K, Creality LD-002H, LD-006, Elegoo Saturn, QIDI I-Box Mono, Peopoly Phenom Noir | `ChituboxCTBArchive` (version 3), after UVtools: 7-bit run-length layers with a per-file XOR scramble key, not the encrypted v4+ format |
| `ctb5e` (`.ctb`), `ctb4e` | Elegoo Mars 3, Saturn 2, Saturn 8K, Saturn S, Jupiter; Phrozen Sonic Mini 8K, Sonic Mighty 8K, Sonic Mega 8K, Sonic Mighty Revo (version 5; version 4 is selectable for older firmware). Their profiles come from UVtools' printer definitions and use the generic resins of their family | `ChituboxCTBEncryptedArchive` (version 4 or 5), after UVtools' CTBEncryptedFile: the same 7-bit run-length layers and XOR scramble as version 3, with the settings block and the signature (SHA-256 of the checksum) encrypted with AES-256-CBC under the key built into Chitubox; layer data itself is not AES encrypted. Version 5 adds the resin parameters. Two-stage motion and the waits are stored per layer |
| `preform` (`.preform.3mf`) | Formlabs Form 4 | `PreForm3MFArchive`: no layers; a 3MF of the plate's models (one object per instance, placed as on the plate, without supports) for PreForm |

### Variable layer height

Resin objects take the same layer height profile as FFF objects (`ModelObject::layer_height_profile`, edited
with the Variable layer height tool: by hand, adaptive or smoothed), when the print option
`sla_variable_layer_height` is on (off by default). The tool is offered for resin printers only with the
option on, and edits with `sla_slicing_parameters()`: the print's `layer_height`, the resin's
`initial_layer_height`, and `sla_min_layer_height`/`sla_max_layer_height` as the limits.

A resin layer is one exposure of the whole plate, so all objects must share one set of layers. `SLAPrint::apply`
builds them once for the print (`update_layer_tops()`, `sla_variable_layer_tops()`), in heights above the plate:
the first layer is `initial_layer_height` thick; each next layer is the thinnest that the objects at its bottom ask
for, where an object without a profile (or with the option off in its own settings) asks for the uniform
`layer_height`, and a height with no model, such as among the supports, also takes `layer_height`. An object's
profile is read in its own Z, from the bottom of the model (lifted by its support elevation) to its top. When the
layers change, every object's slicing is redone. `slice_model()` slices each object on these layers instead of
the uniform grid, so the support slices, merged layers and preview follow them.

Only print files that store each layer's height take them (`SLAArchive::stores_layer_heights()`: GOO, GOO5 and
CTB, encrypted or not, whose layer records carry the layer's Z and whose per-layer-settings flag the writers then
set; UVtools lists Z as a per-layer setting for these). `msla_print_settings()` fills
`MSLAPrintSettings::print_layer_z` from the merged layers' levels, and `layer_z()` returns it. The Anycubic
formats (which UVtools marks as unreliable with per-layer settings), CXDLP, CXDLP v4 and SL1 store one layer
height: with them the print is sliced at the uniform height and a warning says so. PreForm slices the models
itself, so the profile is not used there and no warning is shown.

The output name always ends in the format's extension (`sla_archive_fix_extension`), because printers
pick files by extension. The format also fixes the thumbnail sizes it stores.

The SL1 archive carries no motion settings (the SL1 firmware tilts by its own profile). The MSLA formats
store lift, retract and wait settings, which live on the resin profile (`bottom_layer_count`,
`lift_distance`, `lift_speed`, `bottom_lift_distance`, `bottom_lift_speed`, `retract_speed`,
`wait_before_exposure`; speeds in mm/min) and only affect export, not slicing.

The resin profile can also split the motion into two stages (TSMC), as Elegoo's resin charts do: the lift
distance is the first, slow stage while the layer peels, `lift_distance2` (and `bottom_lift_distance2`)
continues at its own speed, and the retract covers the same total distance, fast first and the last
`retract_distance2` at `retract_speed2`. `wait_after_exposure` and `wait_after_lift` rest the plate after
curing and at the top of the lift. `msla_print_settings` reduces these to what each format can store: only
GOO, `goo5`, `cxdlpv4`, encrypted CTB and the Anycubic zip formats store a second stage and the two waits, so the other
formats lift the whole distance at the first stage's speed. CTB counts the waits in its light-off delay,
while the binary Anycubic and version-3 Creality formats have no place for them and leave them out.
Distances of zero move in one stage, so profiles without these keys
export as before. The print time estimate uses the same reduced settings.

Tilting-vat printers (Elegoo Saturn 4 Ultra, Mars 5 Ultra) peel by tilting the vat, so their resin profile
stores only a token lift of 0.05 mm.

Every format draws its layers through `create_sla_display_raster` (SL1 through its own copy of the
same setup), so the printer profile's anti-aliasing settings reach all of them. `sla_antialiasing` off
thresholds the image (gamma 0); on, the edges are gray, shaped by `gamma_correction`. After drawing, an
`sla::RasterFilter` (`sla_raster_filter`) box-blurs the image by `sla_image_blur` pixels and scales lit
pixels into [`sla_min_grey_level`, 255], before the format's encoder sees it; at the defaults it does
nothing, so older profiles export the same images. The formats then keep as many gray levels as they can
store (7 bits for CTB and `cxdlpv4`, 4 bits for the Anycubic formats, 3 bits for `goo5`). GOO and
`cxdlp` also record the settings in their headers. The binary Anycubic versions 516 to 518 write a gray
level table that lights every gray at full power, as their anti-aliasing level 1 does, so those printers
print gray edge pixels fully lit.

Formlabs printers print only jobs PreForm prepares, and there is no public layer format for them. Their
profile hands the models on instead: `PreForm3MFArchive::rasterizes()` is false, so the rasterize step
draws nothing, and the Formlabs print profile turns supports, pad and hollowing off, since PreForm
adds its own. The preview's time and resin estimate is hidden for them.

Encrypted CTB is written for interoperability with printers whose firmware only accepts it, as UVtools
and mslicer do. The writer only produces the user's own print files; the app never decrypts files made by
CHITUBOX. Profiles whose firmware accepts the unencrypted version 3 use `ctb` instead.

## Projects

A project keeps a resin object's hand-edited support points (`sla_points_status` `UserModified`) and its
drain holes in PrusaSlicer's files and formats (`Metadata/Slic3r_PE_sla_support_points.txt` and
`Metadata/Slic3r_PE_sla_drain_holes.txt`), so PrusaSlicer projects keep theirs too. Generated support
points are not stored: slicing generates them again. Loaded support points count as the user's edits.

## Sending and the Device tab

A resin printer with a connection (`print_host`) gets the Print action next to export. Send writes the
resin file in the background process (`BackgroundSlicingProcess::process_sla` hands it to
`prepare_upload`) and the print host upload queue sends it. The send dialog is the plain print host one:
the FDM options of the vendor send dialogs (time-lapse, bed leveling, plate type) do not apply, so
`current_send_vendor` returns none for resin printers.

The connection's host type picks the protocol. A resin printer left on the default host type is a Prusa
SL1/SL1S (`SL1Host`); the networked Elegoo Saturn and Mars printers use ElegooLink, which speaks SDCP to
them on port 3030: chunked upload to `/uploadFile/upload`, then a start-print command on the
`/websocket` socket with only the file name and the first layer.

Older Elegoo printers (Saturn 3 Ultra, Mars 4 Ultra and other ChiTu boards) speak SDCP V1 instead, which
has no websocket (`SdcpV1.hpp`). ElegooLink first sends `M99999` to UDP port 3000: a V1 printer answers
with its attributes and status (an SDCP 3.0 printer answers in another shape, and one that does not answer
gets the websocket path). The V1 printer is controlled over MQTT, but it is the client: the slicer opens a
small broker and a file server on free ports for the one job, sends `M66666 <broker port>` to the printer,
and the printer connects back to the sender's address and subscribes to `/sdcp/request/<MainboardID>`.
Requests are QoS 1 publishes on that topic, answered on `/sdcp/response/`; status arrives on
`/sdcp/status/`. The upload request (256) carries the file's size, MD5 and a URL on the file server with
`${ipaddr}`, which the printer replaces with the address it connected to, and the printer downloads the
file and reports the transfer in its status. Start (128), pause (129), stop (130) and resume (131) are
requests too, and 64 disconnects the printer at the end. The broker and file server only accept
connections from the printer's address. Because the printer connects in, a firewall that blocks incoming
connections to the slicer stops V1 sending. The protocol follows cassini (MIT) and mslicer's
`remote_print`.

Creality Halot printers use the "Creality Halot" host type (`HalotLink`), the protocol HALOT BOX uses: a
websocket on port 18188. The upload is a `START_FILE` command with the file's name and size followed by
the file as one binary message; the printer answers with `START_FILE`/`START_DATA` progress and `CHECK_DATA`
once it has checked the file, then `START_PRINT` starts it. Status and print commands carry a token made
from the printer's HALOT BOX password (at most 8 characters): its first DES-CBC block under a fixed key,
base64-encoded. Creality does not publish the protocol; it follows the MIT-licensed HalotMageProSharp
library. The connection test asks for the print status, which also checks the password.

Resin printers with a connection are listed under USB & LAN on the Device tab. SDCP printers report
their state there (`sdcp_query_status`: a V1 printer's discovery reply, else the websocket), and opening
one shows `SdcpPrinterDialog`, its status with pause, resume and stop, since these printers have no web
page. A V1 printer's command opens a broker session as above. Other resin hosts are probed for a
reachable port like any network printer.

A Formlabs printer's profile sets the `preform` host type itself, so it needs no connection: its Print
action reads "Open in PreForm", skips the send dialog, and `PreFormLink` copies the `.preform.3mf` out of
the upload queue's temporary file and starts the installed PreForm with it (Windows
`Program Files\Formlabs\PreForm\PreForm.exe`, macOS `/Applications/PreForm.app`, or the app config's
`preform_path`). A physical printer of that host type with an address adds PreForm's `--printer` option,
which makes that printer the upload target. Resin, layer height and supports are chosen in PreForm,
which also starts the print. PreForm's Local API (a separate server program) is not used.

Anycubic's Wi-Fi resin printers (M3 Premium, Mono M5, M5s, M5s Pro, M7 Pro, M7 Max, Mono 4 Ultra, P1,
P1 Max) have no protocol on the local network; they print only through Anycubic Cloud. Their profiles set
the `anycubic_cloud` host type, so they need no connection either: Print saves the file in the download
folder and asks the user to print it from Anycubic's app or website, or from Photon Workshop when it is
installed. See [anycubic-cloud.md](anycubic-cloud.md).

## Exposure calibration

Each resin needs its exposure time found by test prints. Calibration > Resin exposure adds
`sla::ExposureTest`, a generated plate with rows of pins, thin walls and block pairs with narrow gaps, the
features getting larger from left to right, each with its size in millimetres raised in front of it in
seven-segment digits (".3" for 0.3 mm). Too short an exposure loses the thin pins and walls; too long
closes the gaps. Calibration > How to read the resin exposure test, also linked from the notification
shown when the test is added, explains this. The object prints on the build plate (its own `supports_enable` and `pad_enable` are off).
The FDM calibrations in that menu are disabled while a resin printer is selected.

### Several exposure times in one print

When the printer's print file stores each layer's exposure (`SLAArchive::stores_layer_exposures()`: GOO,
GOO5 and CTB, encrypted or not), Calibration > Resin exposure opens a dialog like the FDM temperature tower's: presets of
five times around the selected resin's exposure (±20% or ±40%) fill editable shortest time, longest time
and step fields. A new project gets one test plate per time, each with its time in seconds raised on its
back edge and the per-object option `exposure_time_override` set to it. Other print files have one
exposure for all layers, so the command adds a single plate and the user changes the resin's time between
prints.

`exposure_time_override` (object settings only; 0 uses the material's time) drives the print. Above the
bottom layers, `split_layers_by_exposure()` in the rasterize step splits every print layer whose islands
belong to objects with different times into one raster layer per time, shortest first, each holding only
that time's islands, at the same height. This is the "multiple exposures" method of UVtools' exposure
finder: exposures are not cumulative, each sub-layer gets its full time. Every sub-layer keeps the full
lift, so the plate peels between them. Bottom layers are never split and use the bottom exposure. The
writers take each layer's time and height from `MSLAPrintSettings::exposure()` and `layer_z()` and set the
format's per-layer-settings flag only when the print has sub-layers (or variable layer heights, below). With a print file that cannot store
per-layer times, the override is ignored and a warning says so.
