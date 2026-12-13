---
issue:
---
# Placing objects in the world

## Goal
Add, move and remove the things that stand in the world from inside the engine, with the terrain and trees in view:
roadside props, trees, understory plants and glTF models (buildings, sheds, fences, rocks). Each saves to the file the
tools already use for it, in a form they keep on a re-run, so hand edits and generated content live together.
Builds on `edit-mode.md`.

## What it should do
- A **Place** tool in the edit-mode palette with a browser of what can be placed, by category, with thumbnails. Click
  the terrain to drop one (it stands on the ground, turned to a random or set heading); keep clicking to place more.
  It's then selected for the gizmo.
- **Roadside props:** mailbox, post, stop sign, street-name sign, with `text` and `heading`. Saved to the roads file
  as hand-added props (`edited`), so `road_props.py` keeps them.
- **Trees:** by species (pnw-plants species) and height. Saved to the trees file with `source: manual` and `edited`;
  moved LiDAR trees are marked `edited`, removed ones `removed: true`, as `import_trees.py` expects, so a LiDAR re-run
  keeps them. The scene's instances update live.
- **Understory:** a **Paint** brush (species mix from `place_plants.py`'s mixes or chosen by hand, density, radius) and
  an **Erase** brush. Plants keep `place_plants.py`'s clearances (roads, water, trunks). Placed and removed plants are
  saved to a new plants file beside the trees file (`Name.plants.geojson`: one point per plant, `species`, `scale`,
  `heading`, `source` (`generated` or `manual`), `edited`, `removed`), which QGIS can show. `place_plants.py` moves to
  writing its understory there instead of into the scene, and a re-run keeps hand-placed and hand-removed plants.
- **glTF models:** a model library, every `.glb` under `Game/Resources/Models` (subfolders become categories), with
  thumbnails rendered and cached the first time. Placed as `model` objects in the scene.
- **Scene objects:** primitives and lights can be placed too, from a small list. Duplicate (Ctrl+D) copies the
  selection.
- All of it undoes and redoes, marks the right file unsaved, and saves with Ctrl+S.

## Plan (a PR each)
1. Place tool and browser; props and glTF models; duplicate.
2. Trees, saved to the trees file.
3. Plants file, `place_plants.py` writing to it, the engine loading it; Paint and Erase brushes.

Tests: scripted placement and save into copies, checking the saved files and a capture, raster and DXR;
`test_place_plants.py` and `test_import_trees.py` extended for kept hand edits.

## Out of scope
- Editing road lines and road detail (`road-editing.md`, `road-detail.md`).
- Importing or converting models (they must already be glTF in meters, y up).
- Physics, collision or snapping objects to each other.

## References
- `Tools/terrain/README.md`: roads file props, `road_props.py`, `import_trees.py`, `place_plants.py`.
- `Scenes/pnw-plants.scene.json`, `Scenes/hungerford.scene.json`, `Models/Roadside`.

## Open questions
- None blocking.
