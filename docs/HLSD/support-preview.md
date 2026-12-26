# Support preview

The **Supports** tab, a step between Prepare and Preview, shows the supports an FFF print will get as 3D bodies
before the plate is sliced to G-code, and lets the person remove single branches or columns of the generated support, or
add support by clicking the model.

## What it does

Opening the Supports tab (or **Edit supports** in the Slice button's dropdown) runs the current plate's slicing
pipeline through the support step and stops. The supports are drawn in translucent green over the model on the
Prepare canvas. The model can't be changed in this step: selection, moving, gizmos, the toolbars, the sidebar
and model keys are off, while the view can still be turned and panned. Leaving the tab hides the supports.

The edits belong to the model as it was when they were made. A change made back in Prepare that changes an
object's supports (geometry, settings, painting) drops that object's edits, with a notification, so the Supports
step has to be done again. Moving an object does not change its supports, so its edits stay.

A panel over the view switches between **View**, **Remove** and **Add**. In Remove, the segment under the cursor
(a tree branch between two forks, or a column of normal support) turns orange together with everything that
rests only on it, and a click removes all of that: removing a base branch removes the branches growing from it,
and removing a trunk removes its tree. Other supports are untouched, even next to it. Support interface can't be
picked: it goes away by itself where the support under (or over) it was removed, and stays where kept support
still meets the model. In Add, a click on the
model paints support enforcement there, with a size slider. **Restore removed supports** brings every removed
segment back. After each edit the supports are recomputed and drawn again.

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
- **Drawing (`SupportPreview`).** Owned by the Prepare canvas. It copies every object's support into solid GL
  bodies once, on the UI thread while the worker is idle, so drawing never reads the `Print`: each support
  island becomes a slab from the layer's bottom to its top. After each `Print::apply()` the Plater drops it if
  it is stale: another plate's print, objects added or removed, an instance moved, or the support step
  invalidated. The support painting gizmo hides it, because that gizmo draws its own support preview.
- **Segments (`Support/SupportSegments`).** `SupportIslandGraph` links each island of a support layer to the
  islands it overlaps on the layers below and above. The raft is left out, because it would join everything.
  A segment is a chain of islands where each rests on one island that holds up nothing else; a fork or a
  merge starts a new segment. Removing a segment removes its islands and every island above whose islands
  below are all removed. Picking casts the mouse ray against the top of each island.
- **Removals are object data.** A removal is recorded as a seed, the bottom of the removed segment (print Z and
  a point, in the object's print coordinates), in the hidden object option `support_removed_segments`. Being
  an object option, it is saved in projects, covered by undo, and invalidates only the support step. After
  the generator runs, `apply_support_removals()` rebuilds the graph, finds each seed's island (within 2 mm,
  since regenerated support can move a little), and cuts the removed islands' extrusions and areas out of
  the support layers. The rest of the support is exactly as generated.
- **Interface follows the support.** Interface exists only where support meets the model, so it is never
  removed by hand: an island mostly printed as interface lines is interface, a segment made only of interface
  is passed over by picking, and a seed that lands on one is ignored. Instead, when support is removed,
  `SupportIslandGraph::orphaned_interface()` cuts the interface that stood on it: a roof (interface resting on
  support) loses what lies within 1 mm of removed support below and not over kept support, plus any piece
  left with no kept support under it, layer by layer upward; a floor (interface on the model holding support)
  is cut the same way from the support above it. A roof spanning several branches keeps its part over the
  kept ones. Only interface next to removed support is touched. The interface extrusions in the cut area are
  clipped like the neighbour clip does (`clip_extrusions_out_of()`), and the cut leaves the support islands.
- **The step.** `TAB_ID_SUPPORTS` shows the Plater like Prepare. `Plater::enter_support_step()` locks the
  canvas (`GLCanvas3D::set_support_step()`) and previews the supports in Remove mode; any other tab calls
  `leave_support_step()`. Outside the step, `update_background_process()` notes which objects had their
  support step done before `Print::apply()`; any that lost it had their supports changed by Prepare, and
  `clear_support_edits()` drops their removals and restores their support painting from before the editor's
  first add (kept per volume for the session).
- **Adds are painted.** Add paints enforcement on the clicked surface with the support painting tool's sphere
  brush (`TriangleSelector`), so the generator places the support: tree support joins it to a nearby tree when
  it can, or grows a new one. Seeds of removed segments below and near the click are dropped, so the new
  support is not cut out again.

## Resin printers

The Supports tab works for resin printers too, in the style of Lychee's support editing: the supports are a set
of tips on the model, each holding up a support tree, and editing changes the tips.

- **Preview.** `SLAPrint::set_task()` with `to_object_step == slaposPad` and no single object is a support
  preview (`SLAPrint::support_preview_run()`): every object is processed up to its pad and the print steps
  (rasterizing) are skipped. `BackgroundSlicingProcess::process_sla()` then exports nothing.
- **Tips on the model.** When the preview completes, `show_support_preview()` copies the generated tips of each
  object into `ModelObject::sla_support_points` (object coordinates) as `AutoGenerated`, which `SLAPrint::apply()`
  takes over without invalidating anything. The 3D scene then draws the support trees and pads and raises the
  object onto them, as it does for any object with tips. `SupportPreview::build_sla()` keeps where each tip is
  drawn and draws it as a small sphere.
- **Remove.** Hovering a support tree picks the tip nearest above the point under the cursor; it turns orange,
  and a click deletes that tip. **Add** puts a tip, with the resin print's head diameter, where the model was
  clicked. Either way the object's tips become `UserModified`, so the engine builds the trees from them
  instead of generating tips: a removed tip takes its branch with it, and an added tip is joined to a nearby
  tree or gets its own pillar. **Restore generated supports** sets the tips back to `NoPoints`.
- **Prepare changes.** As for FFF, a Prepare change that invalidates an object's support tree drops its edited
  tips (`clear_support_edits()`).

## Constraints

- Seeds are recorded per object orientation and scale: rotating or scaling the object (not moving it) leaves
  its removals unused until it is turned back.
- A setting change that moves the support by more than 2 mm can leave a seed matching nothing, or the wrong
  segment; the preview shows the result.
- Add needs support to be on: painted enforcement adds nothing while the object's supports are off.
- Preview time is most of a slice on support-heavy models, but none of it is wasted.
- Only the current plate is previewed.
- Resin tips are not saved in projects yet: the 3MF reader and writer for them are switched off.
- Edits made in a project that is saved and reopened are kept, but the painting the editor added counts as
  ordinary support painting from then on: a later Prepare change drops the removals, not that painting.
- The drawing is each layer's support area as a slab, not the extrusions; the G-code preview shows those.
