# UltiMaker printers

UltiMaker support covers three ways of reaching a printer, all native code:

| Printers | Path | File sent |
|---|---|---|
| S3, S5, S6, S7, S8, Factor 4, UM3 | local network, cluster API on the printer | UFP |
| same | Digital Factory (cloud) | UFP |
| Method, Method X, Method XL, Sketch, Sketch Large, Sketch Sprint | Digital Factory only | `.makerbot` |

The UltiMaker 2 family has no network and keeps the regular flow.

## Files

`Utils/UltimakerFormats.*` holds the file work, all pure functions so it is unit tested
(`tests/slic3rutils/test_ultimaker.cpp`):

- **Griffin G-code.** The Griffin firmware (S-series, Factor 4, UM3) reads the block between
  `;START_OF_HEADER` and `;END_OF_HEADER` and needs it on the first line. The printer profiles write
  that header in their start G-code, but some values are only known after slicing, so before a send
  `make_griffin_compatible()` drops Orca's own header block above it and fills in `PRINT.TIME`,
  each extruder's `MATERIAL.VOLUME_USED` and its `MATERIAL.GUID` (the GUID of UltiMaker's generic
  material for the filament type, from `fdm_materials`).
- **UFP.** An OPC zip: `/3D/model.gcode`, `/Metadata/thumbnail.png` (the largest G-code thumbnail),
  `[Content_Types].xml` and the relationships Cura writes.
- **.makerbot.** A zip with `meta.json`, PNG thumbnails and the toolpath. The Sketch family takes the
  G-code as `print.gcode`. The Method family takes `print.jsontoolpath`, which
  `gcode_to_jsontoolpath()` converts from the G-code: moves with absolute `a`/`b` extruder axes,
  temperatures, fan and tool changes. MakerBot does not publish this format; the converter follows the
  public mbotmake converter, so Method prints are unverified on hardware.

## Network

`Utils/UltimakerCloud.*`:

- `LanClient`: the printer's own HTTP API. `/api/v1/system` identifies it, the cluster API
  (`/cluster-api/v1/printers`, `/print_jobs`) gives status and queue, and a job is sent with a
  multipart POST to `/cluster-api/v1/print_jobs/` (no authentication). Older firmware without the
  cluster API gets the file at `/api/v1/print_job`, which needs digest credentials from
  `/api/v1/auth/request` (approved on the printer's screen). The camera is MJPEG on port 8080.
- `discover_lan()`: mDNS `_ultimaker._tcp` through `Bonjour`.
- `CloudClient`: Digital Factory at `api.ultimaker.com`, with a bearer API token. Clusters and status
  come from `/connect/v1/clusters`; a print uploads through `/cura/v1/jobs/upload` (returns a signed
  URL for a PUT) and starts with `/connect/v1/clusters/{id}/print/{job}`. Camera pictures are an
  action whose status is polled for an image URL.
- `SessionStore`: the API token, sealed with `SecretBox` in `<data_dir>/ultimaker_cloud.json`.

Digital Factory has no OAuth flow open to third-party apps, so sign-in takes an API token, which a
workspace admin makes on the Digital Factory settings page (only on the top subscription tier).

## App

- `Utils/UltiMaker.*` is the `htUltiMaker` print host: Test identifies the printer, Upload writes a
  UFP and sends it over the LAN, and the Connection dialog's browse button lists printers found over
  mDNS (`BonjourDialog` with service `ultimaker`).
- `GUI/UltimakerSendBackend.*` is the `SendVendor::UltiMaker` backend of the vendor send dialog. It
  applies to presets with an UltiMaker print host and to the networked UltiMaker models, and lists LAN
  printers (each printer of a group separately) and Digital Factory printers of the same model. A
  cloud job runs through `UltimakerCloudHost`.
- `GUI/DeviceHub/UltimakerProvider.*` is the Device tab rail entry and the Accounts tab entry.
- `GUI/UltimakerDialogs.*`: the API token dialog and the printer status page (status, cores and
  materials, current job, queue size, camera, pause / resume / abort), refreshed on a worker thread.
