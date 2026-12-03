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

Resin printer presets are named `<model> resin` so they do not collide with the machine-model
name, which the profile tool requires to be unique.

## Slicing and export

`BackgroundSlicingProcess` owns one `SLAPrint` for the plater. Plates still carry their FFF
`Print`; `PartPlate::update_slice_context` keeps the technology the plater selected, so a resin
printer always slices through the plater's `SLAPrint`. FFF-only checks in the canvas (filament,
nozzle, wipe tower) are skipped for resin printers.

The output writer is the SL1 archive (`SL1Archive`), readable by Prusa SL1/SL1S. Export refuses
any other extension a resin profile asks for (`.pwmx`, `.ctb`, ...) rather than writing SL1 data
under a name the printer would misread.
