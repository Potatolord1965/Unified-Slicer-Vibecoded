# Snapmaker U1 print setup

Before a print starts on a Snapmaker U1, the send dialog lets the user choose which of the printer's four toolheads prints each project filament and set the per-print options (auto bed leveling, flow dynamics calibration, timelapse). The U1 does not read these from the G-code: its firmware keeps them in the print task config (Klipper object `print_task_config`), which G-code macros set before the job starts. The same steps run for a printer on the LAN (Moonraker over HTTP) and one reached through Snapmaker's cloud (the same Moonraker JSON-RPC calls over the broker, see `snapmaker-cloud.md`).

## Parts

| Part | Role |
| --- | --- |
| `Utils/SnapmakerTask.{hpp,cpp}` | Pure logic: reads the heads from `print_task_config`, builds the settings batch, checks the read-back, carries the settings in the job's extended info, and makes the G-code edits. The transport is passed in. Unit tested in `tests/slic3rutils/test_snapmaker_task.cpp`. |
| `GUI/VendorSendBackends.cpp` (`SnapmakerBackend`, `SnapmakerLanHost`, `SnapmakerCloudHost`) | Lists the heads as the dialog's slots, offers the options, and applies the setup at upload time. `SnapmakerLanHost` wraps the preset's print host. |
| `Utils/SnapmakerCloud` (`Client::read_task`, `Client::apply_task`) | The cloud transport; `apply_task` keeps the query, the batch and the read-back on one broker connection. |
| `Utils/SnapmakerPrinterAgent` | Turns the Device tab's filament slot edits and loads into the U1's filament macros. |

## Flow

1. The dialog reads the heads (`printer.objects.query` of `webhooks`, `print_stats`, `print_task_config`): loaded, type (`filament_type` plus `filament_sub_type`), vendor, colour. Each project filament is matched to the loaded head with the same type, then the same material, then the nearest colour. Printing a filament from a head loaded with another material asks first.
2. On Print, the choices go into the job (`sm_setup`, `sm_map`, `sm_level`, `sm_flow`, `sm_timelapse`). Filaments left unmapped print from the head with their own number, as the printer would choose. A send without printing carries no setup: the printer asks when that file is started from its screen.
3. At upload, the host reads the printer again and refuses unless it is idle. It sends one `printer.gcode.script` batch:
   - `SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=<filament> MAP_EXTRUDER=<head>` for each filament,
   - `SET_PRINT_USED_EXTRUDERS EXTRUDERS=<heads>`,
   - `SET_PRINT_PREFERENCES BED_LEVEL= FLOW_CALIBRATE= TIME_LAPSE_CAMERA=`,

   then reads the config back (`extruder_map_table`, `extruders_used`, `auto_bed_leveling`, `flow_calibrate`, `time_lapse_camera`) and stops the send if it does not match. Nothing is uploaded until the printer has confirmed.
4. The uploaded copy of the G-code is edited: the stock start G-code's `SET_PRINT_AUTO_BED_LEVELING` and `SET_TIME_LAPSE_CAMERA` lines, which would otherwise override the options, are set to the chosen values; and the `filament_colour` / `extruder_colour` entries of mapped filaments take their head's colour, so the printer's screen and preview show what will print. Only lines before the first layer change, and only those comment lists, are touched.
5. The file name gets a date and time suffix. The U1 keeps a file's preview by name, so reusing a name would show the previous file's preview.

## Constraints

- The task config is printer state, not part of the file: it is set right before the upload, and another client changing it in between would win.
- Unloading a head from the Device tab is not mapped: the panel's unload command does not name a head.
- Firmware that does not know these macros refuses the batch, and the send stops with the printer's message.
- The protocol follows the stock U1 firmware as the SnapSend plugin (GPL-3.0) and Snapmaker Orca drive it; it has not been tested against a live printer from this app.
