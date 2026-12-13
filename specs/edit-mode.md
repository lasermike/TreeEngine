---
issue:
---
# Edit mode

## Goal
One place to edit the world in the engine, on which object placement, road editing and road detail are built: an edit
mode with a tool palette, selection, a transform gizmo with terrain snapping, undo and redo, and saving that changes
only what was edited and warns before edits are lost. Today editing is spread over the debug UI (typed transforms,
prop editing) and unsaved edits vanish on reload.

## What it should do
- **Tab** enters and leaves edit mode. Edit mode frees the mouse (right-drag looks), keeps the fly and walk cameras
  and their keys, and shows a tool palette and a properties panel for the selection. The debug UI still works.
- Tools: **Select** (click; Shift adds, Ctrl toggles, Esc clears), **Move**, **Rotate**, **Scale** (W/E/R while in
  edit mode). Later specs add tools to the same palette.
- Selection works on scene objects (primitives, trees, fixed trees, graphs, models, terrain) and roadside props, in
  raster and DXR. Picking is CPU-side (bounds, then triangles or terrain heights), as prop picking is today. The
  selection is highlighted.
- **Gizmo** in the viewport, world or local axes:
  - objects on terrain snap to the ground: moving keeps their base on the surface, rotation is yaw only; Alt frees
    them;
  - grid snap (toggle, step settable, default 1 m) and angle snap (default 15°);
  - several selected objects move, turn and scale together about their center;
  - the properties panel shows and takes typed values.
- **Undo and redo** (Ctrl+Z; Ctrl+Y or Ctrl+Shift+Z) for every edit, one step per action (a whole gizmo drag, a typed
  value, a removal). The history is cleared on scene load.
- **Unsaved edits** are marked in the window title and the panel. Loading or reloading a scene, or quitting, asks
  Save / Discard / Cancel.
- **Save** (Ctrl+S) writes every edited file at once: the scene (as Save and Save As do today) and the roads file
  (as prop saving does today), staged so a failed save changes nothing. Edits to built-in scenes follow today's rules
  (Save As into `UserScenes`); roads edits save into the source tree as prop saving does.
- Today's prop editing (select, move, turn, remove, save) moves onto edit mode, with the gizmo and undo.
- Edits read and write features through an interface by id and by region, not by whole file, so the roads, trees and
  plants files can later be split into region tiles without reworking the editor (see Scaling below).

## Plan (a PR each)
1. Edit mode toggle, palette, selection and highlight, undo/redo stack, dirty tracking and the Save/Discard/Cancel
   prompt. Prop editing moved onto it.
2. Transform gizmo with terrain, grid and angle snapping, multi-select.

Tests: a scripted edit, undo, redo and save in `Tests/RenderRegression` (as `test-prop-editing.ps1`), into a copy,
comparing the saved files with expected ones, in raster and DXR. Captures don't change outside edit mode.

## Scaling
Today the roads and trees are each one GeoJSON file read whole at load. A county-sized map would make them tens to
hundreds of MB. QGIS copes with that; one file read whole doesn't. Later (a separate spec): keep the authoring files
QGIS-friendly GeoJSON but split into region tiles, and bake them into the terrain package as a streamed, spatially
indexed binary the engine reads. This spec only keeps the editor's reads and writes per region so that change stays
local.

## Out of scope
- Placing new things (`object-placement.md`), editing road lines (`road-editing.md`), road detail
  (`road-detail.md`).
- Terrain sculpting and painting.
- Tiled feature files and a floating origin.

## References
- `Game/ObjectSelection.h`, `Game/DebugObjectSelection.h`, `Game/DebugGizmoAdapter.h`, `ThirdParty/ImViewGuizmo`,
  `Game/Terrain.cpp` (`PickProp`), prop editing in `Game/Game.cpp`.
- `Scenes/README.md` (saving), `Tools/terrain/README.md` (editing props in the engine).
- `Tests/RenderRegression/test-prop-editing.ps1`. Earlier: #33 (user controls, mouse look).

## Open questions
- None blocking.
