---
issue:
---
# Road detail per stretch: wear, decals and litter

## Goal
`roadWear`, `roadEdges`, `roadDecals` and `roadLitter` are scene-wide today, so a busy county road and a quiet drive
under the firs get the same potholes and needles. Let each road, or a stretch of one, set its own, and let single
decals and litter be placed by hand where the site photos show them. Builds on `edit-mode.md` and `road-editing.md`.

## What it should do
- The scene values stay as defaults. A line can override any of them, and so can a stretch of a line (from and to
  distances along it, blending over a few metres at each end). Set in the properties panel of the Road tool, live.
- **Placed decals:** pothole, patch, crack, oil stain, puddle, from the Place browser: placed on the road surface,
  moved, turned, scaled and removed with the gizmo, in raster and DXR. Placed decals are drawn in addition to the
  generated ones.
- **Litter brush:** paint and erase needles, bark flakes, leaves and small stones along a road; strength per stroke.
- All saved in the roads file on the line's feature (flat attributes for overrides; stretches and placed decals as
  points or a JSON-string attribute keyed to the line's `id`), so QGIS round-trips them and `import_roads.py` keeps
  them.
- Undo, redo and Ctrl+S as in edit mode.

## Plan (a PR each)
1. Per-line and per-stretch overrides.
2. Placed decals.
3. Litter brush.

Tests: `terrain-road-surfaces` scene extended with overrides and placed decals, golds in raster and DXR; a scripted
edit-and-save test.

## Out of scope
- New decal or litter textures (they come with `road-materials.md`'s photos).
- Weather-driven wetness.

## References
- `specs/road-materials.md` (#36), `Scenes/README.md` (`roadWear`, `roadEdges`, `roadDecals`, `roadLitter`),
  `Shaders/RoadWear.hlsli`.

## Open questions
- None blocking.
