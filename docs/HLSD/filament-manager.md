# Filaments tab (Filament Manager)

The Filaments tab, right after Accounts in the top row, is the user's spool inventory and the filament each print takes from it. Its layout follows Bambu Studio's Filament Manager so people coming from there find the same controls; the bookkeeping is local and works with every printer brand.

## Pieces

- `src/slic3r/Utils/FilamentTracker.{hpp,cpp}`: the database and every operation on it (spools, slot assignments, captured jobs, subtracting and undoing). Pure functions on a loaded `json`, unit tested in `tests/slic3rutils/test_builtin_printer_links.cpp`. Stored in `<data_dir>/filament_tracker/spools.json`; the Python plug-in's file of earlier builds is read when that file does not exist yet, so saved spools carry over.
- `src/slic3r/GUI/FilamentManagerPanel.{hpp,cpp}`: the tab. A web view on `resources/web/dialog/FilamentManager/index.html`, built the first time the tab is shown (`LazyPage`, never prebuilt, since every web view starts browser processes). The page posts commands (`save_spools`, `duplicate`, `archive`, `delete`, `assign`, `complete`, `undo`, `discard`, `options`); the panel runs each on the database and pushes the whole state back with `HandleStudio`.
- `BackgroundSlicingProcess` calls `FilamentTracker::capture()` for every G-code export and host upload, and `Plater` for each plate's G-code when a .gcode.3mf is exported or sent (Export plate sliced file, Print plate, Send, use_3mf uploads). The same file captured again (exported, then sent) is one job; the listener set by `FilamentManagerPanel::install()` refreshes the tab and posts low-stock notifications.

## Page

- Toolbar: All / In this project (Bambu's All / AMS: the project's filament slots and the spools given to them), brand and material filters, search, Group (by brand and material, with the spool count and grams left), History, Add filament.
- Add filament: by hand (brand, material, colour, linked presets, current and total net weight, empty spool weight or a scale reading, cost, note, how many identical spools), or from this project (Bambu's Read from AMS: pick the project's filament slots and add a spool for each, linked to its slot).
- Each spool row: colour, name, material, preset, remaining as "530 g / 1000 g" with a bar (orange below the low-stock limit), Edit, Duplicate (a new full spool), Delete (confirmed). Used up hides a spool but keeps its history.
- Bambu subtracts filament when a print finishes, which the app can't see for every printer, so exports and uploads wait in a "Prints to count" banner for Printed / Failed part way / Not printed. The History dialog lists every captured print with Undo, and has the option to subtract at upload instead.

A spool links to any number of filament presets (`presets`; the first is also kept in `preset` for older versions reading the same file), so one physical spool can be used from each printer's own preset. Each slot remembers the preset its spool (or an explicit "no spool") was chosen for (`slot_presets`); when the project's filament in that slot changes, the choice is dropped and the slot gets the emptiest spool linking the new preset. Picking a spool by hand links the slot's preset to it and moves that slot's waiting prints to it. A captured job records the spool of each slot (`spools`), so later project changes don't move it, and Undo gives back what actually came off each spool.

The edit dialog can also make a filament preset for the spool (Bambu Studio 2.9.1 added the same): it clones a chosen preset as a user preset named `<name> @<printer>`, compatible with that printer, with the spool's brand, colour (`default_filament_colour`) and cost and a filament id from `new_user_filament_id()` (the Create filament dialog's rule), and links it to the spool.
