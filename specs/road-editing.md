---
issue:
---
# Fine-tuning roads and trails in the engine

## Goal
Roads, driveways and trails are laid out in QGIS, but they're best judged on the terrain among the trees. Let them be
fine-tuned in the engine (nudge a centerline, change a width or a surface) with the ground regraded at once, so a
moved road shows its real cuts, fills and ditches without a QGIS round trip and a package re-import. Builds on
`edit-mode.md`.

## What it should do
- A **Road** tool in the edit-mode palette. Selecting a line shows its control points as handles on the ground:
  drag a point, insert one by clicking the line, delete one, split a line at a point, join two ends. New lines can be
  drawn by clicking points, though QGIS stays the main tool for layout.
- The properties panel edits a line's `kind`, `surface`, `width`, `shoulder`, ditch and `name`, shown live.
- Saving follows `finish_road_edits.py`'s rules: changed and new lines marked `edited`, deleted imported or generated
  lines kept as `removed`, unchanged features keeping their exact text, props placed again for edited lines. QGIS can
  open the file at any point.
- **Live regrade.** An edited road or driveway is regraded at once with `RoadGrading`'s rules, into a height overlay
  over the affected terrain tiles: throttled while a point is dragged, exact on release. The overlay is used by
  raster and DXR rendering, the walk camera, picking, and placement. Trails aren't graded and simply follow the
  ground, as now.
  - Grading needs the natural (ungraded) ground. Away from roads the package's heights are natural already, so
    `import_heightmap.py --roads` also writes a sparse **grading delta** (graded minus natural) for just the samples
    it changed, about 3% of Hungerford's (a few MB, against 50 MB for a full second copy). Natural ground = package
    height minus delta.
  - The scene builds the overlay at load from lines edited since the package was graded, so the engine always matches
    the roads file. A package re-import bakes the edits in and the overlay goes away.
- Props, trees and plants on ground that moved follow it in height. Plants left standing on a moved road are
  highlighted, and a button clears them by `place_plants.py`'s clearance rules.

## Plan (a PR each)
1. Line editing (points, split, join, properties) and saving by `finish_road_edits.py`'s rules. Edited roads drape on
   the ground ungraded until PR 2.
2. Grading delta written by the importer; run-time regrade overlay in rendering, DXR, the walk camera and placement.

Tests: scripted edits saved into a copy of `RoadsTest.roads.geojson`, compared with an expected file and with what
`finish_road_edits.py` makes of the same edit; regrade captures (raster and DXR) compared with a package re-imported
with the edited roads; `test_finish_road_edits.py` extended.

## Out of scope
- Drawing whole networks (QGIS does that).
- Per-stretch wear, decals and litter (`road-detail.md`).
- Terrain sculpting beyond road grading.

## References
- `Tools/terrain/README.md`: roads file, editing roads in QGIS, `finish_road_edits.py`, grading.
- `Game/RoadGrading.h`, `Game/RoadNetwork.h`, `Game/RoadMesh.h`, `Game/Terrain.cpp` (`LoadRoads`).
- Earlier: #19 (trails), #26 (drive gravel), #36 (road materials).

## Open questions
- None blocking. (Ungraded heights: stored as a sparse grading delta, decided in planning.)
