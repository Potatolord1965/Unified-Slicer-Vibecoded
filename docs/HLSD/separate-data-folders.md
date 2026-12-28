# Copies with their own data folder

A copy of the app started with `--datadir <folder>`, or with a `data_dir` folder next to the
executable, runs beside the installed app without reading or changing its settings or sign-ins.
Everything the app writes itself lives in its data folder. The system keeps some things per user
instead, so those are told apart by `DataDirScope` (`src/slic3r/Utils/DataDirScope.{hpp,cpp}`).

`DataDirScope::id()` is empty for the installed app's default folder and otherwise a UUID made from
the folder's normalised path, so the same folder always gets the same sign-ins.

| Kept by the system | Installed app | Copy with its own folder |
|---|---|---|
| Orca sign-in (`wxSecretStore`) | `OrcaSlicer/Auth` | `OrcaSlicer/Auth/<id>` |
| Unlayered device token (`wxSecretStore`) | `UnifiedSlicer/UnlayeredAccount` | `UnifiedSlicer/UnlayeredAccount/<id>` |
| Web page cookies and storage | The web view's default place | `<folder>/webview`; on macOS a data store named by the id (macOS 14 and later) or one kept in memory (earlier) |
| Single-instance check | By executable | By executable and id |
| File types and `orcaslicer://` (Windows registry) | Claimed again at start and after Preferences | Left with their owner; the link is taken only when nothing opens it. Ticking a box in Preferences still claims it |

Constraints:

- The names in the "Installed app" column must not change: an update would sign the user out.
- Moving or renaming a copy's folder changes its id, so that copy asks for the Orca and Unlayered
  sign-ins again.
- New code that stores something outside the data folder has to go through `DataDirScope`.
