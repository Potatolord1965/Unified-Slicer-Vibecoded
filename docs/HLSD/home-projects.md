# Home tab: project lists

The Home tab's main board (`resources/web/homepage`) has two project lists.

- **Recently opened** is this app's recent-projects history (`MainFrame::get_recent_projects`), shown
  as one row: the page hides the cards that would wrap (`ApplyRecentRowCap` in `js/home.js`).
- **All projects** lists every project file the app can find: the 3MF projects in the folders the
  person chose (app config section `project_folders`), plus the projects in the recent lists of this
  app and of the other slicers installed (OrcaSlicer, Bambu Studio, the Orca forks and PrusaSlicer,
  found by `OtherSlicers::find`). Each file is listed once, newest first, with the slicers that
  opened it.

Both lists share one item template and switch together between cards and rows (card or list view,
remembered per machine in the page's local storage).

## Sorting All projects

All projects can be sorted by last modified (the default), recently opened, date created, name,
printer, file size or location, and the order reversed. The page sorts (`SortProjects` in
`js/home.js`) from fields the search sends with each project; the choice is remembered in the page's
local storage like the view. Projects missing the value sorted on stay at the end in either direction.

- **Recently opened** uses the project's best place in any slicer's recent list (`recent_rank`), since
  those lists keep an order but no times. Projects in no recent list follow, newest first.
- **Printer** is the printer preset the project was saved with (`ProjectLibrary::project_printer`,
  `printer_settings_id` from the project config). Reading it decompresses that entry, so it is cached
  per file and modified time for the next search, and cloud-only files are not read. The list gets a
  heading per printer.
- **Date created** comes from the file system and is unknown on some Linux file systems.

## Renaming and moving a project

Each project's menu (its More button, or a right-click) renames it in place or moves it to another
folder (`WebViewPanel::RenameProject`/`MoveProject`). `ProjectLibrary::move_project` never replaces an
existing file and falls back to copy-then-delete across volumes. The app's recent list
(`MainFrame::rename_recent_project`) and the open project follow the file, so neither points at the old
path. Other slicers' recent lists are theirs and are left alone. A project moved to a folder that All
projects doesn't search (and not in the app's recent list) would drop out of the list, so the app offers
to add that folder.

## Finding the projects

`ProjectLibrary::collect` (`src/libslic3r/ProjectLibrary.{hpp,cpp}`) does the search and is unit
tested. A file found in a folder counts as a project only when it is a 3MF that a slicer saved with
its settings (`Metadata/project_settings.config` for the Orca family, `Metadata/Slic3r_PE.config` for
the PrusaSlicer family). Only the archive's central directory is read for that. Plain model 3MFs and
sliced `.gcode.3mf` files are left out. Files from a recent list are taken as projects without the
check, since a slicer opened them as one.

The search runs on a worker thread (`WebViewPanel::SendAllProjects`) when the page loads, when a
folder is added or removed, on **Refresh**, and when the recent list changes (at most every 15
seconds). It is bounded in depth, project count and entries visited, so choosing a whole drive
cannot stall it, and it stops when the app closes. A newer search supersedes one still running.

## Cloud-only files

Documents folders are often synced by OneDrive or a similar Files On-Demand service. Reading a
placeholder file downloads it, so a search would pull the whole library down. Such files
(`ProjectLibrary::is_cloud_only`, from the Windows file attributes) are listed without being opened:
no project check and no thumbnail.

## Thumbnails

The list is sent without pictures. The page asks for the thumbnails of the cards scrolling into view,
in batches (`homepage_get_project_thumbnails`), and `WebViewPanel::SendProjectThumbnails` reads them
from the 3MFs on a worker thread. Recent projects keep the thumbnails `MainFrame` already loads.
