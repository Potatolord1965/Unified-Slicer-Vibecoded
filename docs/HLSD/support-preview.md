# Support preview

The support preview shows the supports an FFF print will get, as 3D bodies in the Prepare view, before the
plate is sliced to G-code, and lets the person remove whole supports or add support by clicking, without the
paint tool.

## What it does

The Slice button's dropdown has **Preview supports** (FFF printers only). It runs the current plate's slicing
pipeline through the support step and stops. The supports are drawn in translucent green over the model in
Prepare, with a panel saying that slicing the plate continues from them. The same entry then reads
**Hide support preview**.

A panel over the view switches between **View**, **Remove** and **Add**. In Remove, the support under the
cursor turns orange and a click removes it. In Add, a click on the model adds support there, with a size slider.
After each edit the supports are recomputed and drawn again.

Slicing the plate afterwards does not redo that work: the object steps are cached, so the slice runs only the
wipe tower, skirt/brim and G-code export.

## How it works

- **Engine (`Print`).** `Print::set_task()` with `to_object_step == posSupportMaterial` asks the next
  `process()` to stop after the per-object steps and the support clip against neighbouring objects, before
  `psWipeTower`. All object steps run, not just slicing and support: normal support reads perimeters and
  bridge infill, so a shorter pipeline would preview different supports than the slice prints. The request
  is consumed by the next `process()`, so a later run is always a full slice; any other task clears a
  pending request. `support_preview_run()` tells whether the last (or running) `process()` was a preview.
- **Background process.** `BackgroundSlicingProcess::process_fff()` returns after `Print::process()` for a
  preview, without the slicing-finished event or G-code export, and tags its completion event
  (`SlicingProcessCompletedEvent::support_preview()`).
- **Plater.** `Plater::preview_supports()` applies the model, refuses what `reslice()` refuses, and starts the
  preview task, or shows the supports at once when the support step is already done. On completion a preview
  never makes the plate's slice valid; `Plater::priv::show_support_preview()` builds the drawing.
  `reslice()` stops a running preview (ignoring its stale completion event) and hides the drawing.
- **Drawing (`SupportPreview`).** Owned by the Prepare canvas. It copies every support layer's extrusions
  into GL models once, on the UI thread while the worker is idle, so drawing never reads the `Print`.
  After each `Print::apply()` the Plater drops it if it is stale: another plate's print, objects added or
  removed, an instance moved, or the support step invalidated. The support painting gizmo hides it,
  because that gizmo draws its own support preview.
- **Clusters.** `SupportPreview::build()` splits each object's support into connected clusters: islands of
  consecutive support layers that overlap belong together (union-find), so a column of normal support or a
  whole tree is one cluster. The raft is left out, because it would join everything. Each extrusion goes to
  the island it starts in. Picking casts the mouse ray against each cluster's layer footprints.
- **Edits are support modifiers.** Remove adds a support blocker box over the cluster's bounds, reaching
  2 mm above its top so it covers the overhang the cluster holds up. Add puts a support enforcer cube at the
  clicked point. Both are ordinary `SUPPORT_BLOCKER`/`SUPPORT_ENFORCER` volumes: every generator honours
  them, projects save them, undo covers them, and they show in the object list where they can be edited or
  deleted. No new engine code or file data was needed.

## Constraints

- A blocker covers a box, so it also blocks another overhang inside that box.
- Add needs support to be on: an enforcer adds nothing while the object's supports are off.
- Preview time is most of a slice on support-heavy models, but none of it is wasted.
- Only the current plate is previewed.
- The drawing is extrusion geometry at each layer's height, like the G-code preview's support, not a mesh.
