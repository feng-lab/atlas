# Working with a local Atlas

Open a tracing-enabled Atlas on the same machine first. The skill's start
command connects to the running application and reads its scene protocol. Select a stable local image file. Live work uses Python 3.12+ with
`grpcio-tools` and `jsonschema`. The numerical tools also use NumPy and
SciPy. Use a suitable local Python environment or let uv supply these
dependencies. The first uv run can require network access.

With known native soma coordinates and a radius in XY voxels, create a
project once. Replace the placeholders. Use `--spacing DX DY DZ` only with
known calibration. Channel and time are zero-based.

```sh
uv run --script scripts/atlas_trace.py start PROJECT --image IMAGE --soma X Y Z --radius R
```

## Explore the live scene

The bundled Python client gives access to the full Scene RPC independently
of the project commands. For example, follow a shaft with an oblique slice,
hide one overlay, or vary the display range of a single channel. A private
tracing tree still shares the live camera and scene settings with the user.
Use an agent-controlled scene for experiments. For isolated comparisons
see [Inspect in 3D](#inspect-in-3d).

From the skill's `scripts` directory start Python with
`uv run --no-project --python 3.12 --with grpcio-tools --with 'jsonschema>=4.18' --with numpy --with scipy python`.
You can explore before choosing a soma or creating a project.

```python
import atlas_trace
from atlas_agent.scene_rpc import SceneClient

client = SceneClient(launch_if_missing=False)
# If needed, load local inputs or a saved scene and check the returned status.
# result = client.load_sources([absolute_image_path, absolute_swc_path])
objects = client.list_objects().objects
for obj in objects:
    print(obj.id, obj.type)
for i in [0, 1, 2, 3, *(o.id for o in objects)]:
    params = client.list_params(id=i, refresh=True).params
    current = client.get_param_values(id=i)
    for p in params:
        print(i, p.json_key, current.get(p.json_key), p.description, p.value_schema)
```

IDs 0 through 3 control the camera, background, axes and global settings
including cuts. Inspect each image and SWC by its own ID. Rediscover keys
and constraints after changing the available controls. Camera helpers such
as `camera_reset_view` and `camera_orbit` return suggestions to apply.

For example, set `image_id` to the selected image and check the keys above.
Adapt the assignments to the question. Use a fresh output path.

```python
from pathlib import Path

def apply(edits):
    check = client.validate_apply(edits)
    if not check["ok"] or not client.apply_params(edits):
        raise RuntimeError(check)

edits = [
    dict(id=0, json_key="Camera 3DCamera",
         value=client.camera_reset_view(mode="XY", ids=[image_id])),
    dict(id=image_id, json_key="Sampling Rate Float", value=4.0),
]
restore = []
for edit in edits:
    key = edit["json_key"]
    before = client.get_param_values(id=edit["id"], json_keys=[key])
    restore.append(dict(edit, value=before[key]))
apply(edits)
try:
    for edit in edits:
        print(client.get_param_values(id=edit["id"], json_keys=[edit["json_key"]]))
    shot = client.screenshot_3d(width=1024, height=768,
                                path=Path("shaft.png").resolve(), overwrite=False)
    if not shot["ok"]:
        raise RuntimeError(shot)
finally:
    apply(restore)
```

For a pick, use `frame = client.trace_capture(image_id=image_id, channel=channel,
time=time, width=w, height=h)` while the desired view is active. Pass a pixel
from **that frame** to `client.trace_pick(frame=frame, x=x, y=y)`. Compare
all candidate depths with the original signal. A private PNG or a resized
screenshot has no live picking context. Use the 3D scene's slice settings
or the orthogonal projections below for checks across planes.

## Inspect in 3D

`render` and `report` start Atlas privately and need only Python 3.12+
and access to the saved source. Use `--atlas PATH` for an application
bundle, installation directory or executable outside the standard locations.
Use `--image FILE` for a moved copy with the same checksum.

```sh
python3 scripts/atlas_trace.py render PROJECT WHOLE --expect-snapshot ID
python3 scripts/atlas_trace.py render PROJECT DETAIL --center X Y Z --span HEIGHT --direction 0 0 1 --direction 1 0 1 --window LOW HIGH --trial TRIAL --expect-snapshot ID
python3 scripts/atlas_trace.py report PROJECT REVIEW.html --branch NAME --expect-snapshot ID --direction 0 0 1 --direction 1 0 1 --reason "Why this attachment" --alternative OTHER "Why the other route remains plausible"
```

- The default perspective fits the full volume. Aim at a voxel center in
  absolute XYZ. Span sets the vertical field at that point in the project's
  spacing units. Directions point from eye to target along calibrated axes.
  Repeat them in one command to reuse the loaded image. Use `--up X Y Z`
  to control roll and `--size W H` for output pixels.
- Use `render.json` to pair source and overlay PNGs. The mint SWC and
  optional orange fit appear on top by default. Try `--depth-tested` to
  check occlusion, `--style tube` to show radii and `--mode dvr` to
  complement maximum intensity projection. At high magnification, try
  `--sampling-rate 16` to check sensitivity to ray stepping. Confirm
  seed coordinates with `views` and `depth`. Check the clean image for
  evidence hidden by the overlay. Line mode draws edges and may omit
  isolated points. Keep the SWCs beside `views.animation3d` to reopen
  the views in Atlas. The animation records the local source path.
- `report` accepts the same camera and display options. Repeat
  `--alternative BRANCH REASON` to show complete competing trees. Review
  the snapshot labels before sharing. The HTML embeds the captures and
  can be opened offline. Export full SWCs separately for editing.

## Locate shafts and check crossings

Start with the whole image. Make fresh view folders after edits. For a
closer check, narrow the displayed region and the depth of each projection.
These controls affect inspection only. Keep the project on the full image.

```sh
uv run --script scripts/atlas_trace.py views PROJECT WHOLE --expect-snapshot ID
uv run --script scripts/atlas_trace.py depth PROJECT --point X Y --point X2 Y2 --radius R --threshold RAW
uv run --script scripts/atlas_trace.py views PROJECT DETAIL --center X Y Z --radius RX RY RZ --slab-radius SX SY SZ --window LOW HIGH --trial TRIAL --expect-snapshot ID
```

Compare each Atlas source PNG with its `-overlay.png` partner. Mint
marks the saved tree and orange the current trial, including any parent
bridge. Use `views.json` for the voxel origin, window and inclusive
depth ranges. Keep these files private.

- Each display axis follows the plane name, right then down. Use integer
  voxel centers and half widths. By default each plane projects the
  entire box. The third slab radius controls XY, the second XZ and the
  first YZ. Zero gives a single slice. Add the origin to
  each pixel coordinate to recover the corresponding voxel indices.
- For `depth`, choose absolute XY points along **both** sides of a contact.
  Use radius zero for an exact column or a small radius to allow for
  placement error. Each batch reads one bounding box across all depths.
  Group nearby clicks so the block fits in memory.
- Compare the measured XYZ positions of **all** local maxima above the
  raw cutoff, including dimmer ones. Equal connected maxima form a single
  peak. Its `z_range` is the plateau extent. Peaks at the edge of the
  search disc may continue outside it. Check the centerline through
  successive slices before inferring a fork or choosing a seed.

## Trace and review through the commands

Use `--branch NAME` for any working copy other than main. Pin the snapshot
returned by `status` with `--expect-snapshot`. Reinspect the tree after every
edit. Its node indices may change. To bring in a complete alternative in
the same native voxel frame, run `import PROJECT FILE.swc --as-branch NAME`
through the script. Atlas parses the SWC. An import does not verify that
the file belongs to this neuron.

```sh
uv run --script scripts/atlas_trace.py seeds PROJECT --seed X Y Z --seed X2 Y2 Z2 --independent --seed-relative --dense --fit-scales 1 1.5 --expect-snapshot ID
uv run --script scripts/atlas_trace.py guide PROJECT --parent P --via X1 Y1 Z1 --via X2 Y2 Z2 --target X Y Z --radius R --method smart_pinned --expect-snapshot ID
uv run --script scripts/atlas_trace.py trials PROJECT --id TRIAL
uv run --script scripts/atlas_trace.py bridge PROJECT TRIAL --parent P --node FIRST --radius DISTANCE --expect-snapshot ID
```

- For native placement on the host omit `--independent`, `--seed-relative`
  and `--fit-scales`. Optionally supply `--radii R1 R2` in lateral voxels.
  Each seed is tested at every requested scale and initial radius. One
  fit per RPC keeps dense paths separate. Increase `--batch-size` to group
  seeds per request. Completed batches remain accessible via `trials`
  if a later RPC fails.
- For a direct fit omit `--via`. To guide a route through a crossing, choose
  well-supported landmarks on each side and repeat `--via` in traversal
  order with `smart_pinned`. Atlas fits the radii and keeps the landmarks
  and target fixed. Review the entire trial, especially the signal between
  pins. Compare a direct fit or another route before accepting one edit.
- For missing branches use the [candidate scan](#compare-possible-branches-at-several-signal-levels).
  For weak links run `weak PROJECT --threshold SIGNAL` with the same
  script. It examines all saved edges and reports groups of dips below
  the raw intensity level, their anchors and minima. It needs the full
  channel in memory and finite signal on all edges. Check a guided fit
  against the source, especially if a forced endpoint spans a gap.
- Compare trials as described in the skill. Use `bridge` to check the
  connection from tree node P to a selected zero-based trial chain index.
  It reads the verified source around that segment. Its radius uses
  **spacing units**. Compare direct and best nearby minimum intensity,
  check the returned XYZ route, and consider other parents. A bright
  detour may belong to another neuron. Store the JSON with the decision.

After a host edit, `repeat PROJECT OLD_ID --expect-snapshot ID` refits
an independent seed with the original settings and returns a fresh trial.
Use `--from-branch OLD_NAME` to repeat one from another working copy in
the same project. Check `identical` before reusing any chain indices.
Review the new parent and connection even when the native fit matches.
For hosted fits and guides, inspect the new tree and choose a fresh trial.

Choose **one** appropriate action for the reviewed state. Keep unresolved
choices in the project. Supply an optional local JSON file with
`--evidence` to any decision. The project stores a copy of its contents.

```sh
uv run --script scripts/atlas_trace.py review PROJECT TRIAL --decision deferred --reason "Check the crossing in depth"
uv run --script scripts/atlas_trace.py accept PROJECT TRIAL --reason "The native extension follows the shaft" --expect-snapshot ID
uv run --script scripts/atlas_trace.py attach PROJECT TRIAL --parent P --nodes FIRST LAST --reason "Verified this interval and junction" --evidence bridge.json --expect-snapshot ID
```

`review` also supports `rejected` and works offline. `accept` replays the
native proposal, checking that it matches the original. Independent fits
require `--as-branch NEW_NAME` to become their own trees. For an independent
fit that crosses the desired junction, `attach` adds only the explicitly
reviewed chain interval to the pinned host. The new edge runs from P to
FIRST. FIRST and LAST are inclusive, and descending indices reverse the
order. The original samples and radii are retained. Review the connecting
edge and both ends before choosing this edit. It does no refitting.

Run `support` again to check for missed continuations. Inspect weak links,
forks and competing reconstructions before exporting. After changes,
evaluate new trials against the updated host. CLI edits leave private
SWCs in Atlas. For many edits reuse one connected Python session.

## Iterative Python use

For iterative work keep a connected Python process for a batch of trials.
Open the shell in this skill's scripts folder. In a portable installation
the local Python modules are beside `atlas_trace.py`. In a source checkout
the bootstrap import below locates them. A suitable interpreter can run
the example directly. For uv use the [live scene environment](#explore-the-live-scene).
Use absolute paths for projects and images.

```python
import atlas_trace
from atlas_agent.scene_rpc import SceneClient
from atlas_agent.tracing import TracingSession
from atlas_agent.trace_topology import inspect_topology

client = SceneClient(launch_if_missing=False)
# For a new project, start directly here instead of running the start command.
# session = TracingSession.create(project, client=client, image=image,
#                                 soma=xyz, radius=radius, spacing=spacing)
saved = TracingSession.open(project, branch=working_copy)
session = saved.connect(client)
graph = session.snapshot()
report = inspect_topology(graph, spacing_xyz=session.config["spacing"])
```

For a moved source use `saved.connect(client, image=new_path)`. Atlas checks
the original file digest and metadata. The location override lasts for this
session. If starting from a confirmed shaft without a known soma, inspect the image
with the client first. Keep the target identity explicit. Never invent a
soma to satisfy a command. Each connect rechecks the file and creates a
new private tree. Save before ending a session. Do not discard unsaved
scene objects on behalf of other writers.

- `session.tree()` reads the pinned live tree. Use
  `client.trace_capture(**session.source, width=w, height=h)` to inspect
  the current 3D view. `client.trace_pick(frame=frame, x=x, y=y)` probes
  all candidate depths at a saved pixel. Check which objects are visible.
- `client.trace_voxels(**session.source, origin=xyz, size=extent)` returns
  raw base-level signal. The box must be in bounds. Its `as_numpy()` view
  is indexed ZYX. Local measurements remain in full-image coordinates.
- Try seeds in the middle of well-supported shafts. Test several scales
  when necessary. For thick structures also try approaching from thinner
  parts. Preserve native radii. The soma's internal SWC links can be schematic.

```python
trials = session.trace_seeds(seeds_xyz, dense_output=True)
# Independent growth can use seed_relative, seed_radius and fit_scale.
alternatives = session.trace_seeds(
    seeds_xyz, independent=True, seed_relative=True, dense_output=True,
)
```

Each trial has an ID, snapshot, parameters and native result. Inspect
`trial["result"].get("rejection")` before calling
`session.trial_path(trial["id"])`. This gives XYZR and includes any
original parent. Use `trace_spans.match_trace_spans` for shared stretches,
`trace_sections.find_weak_trace_regions` for dim links or
`trace_exits.find_trace_exits` for missing branches. These modules are in
`atlas_agent`. Use consistent distance and radius units.

For a gap test `session.trace_to(parent_index=i, target=xyz, radius=r,
method="smart_pinned")` against the surrounding signal. When alternatives
remain plausible keep a record with `session.review(trial_id,
decision="deferred", reason=why, evidence=measurements)`. Evidence must be
JSON-compatible. Apply a reviewed fit with `session.accept(trial_id,
reason=why)`. For an independent trial supply a new `as_branch` name and
keep the returned session. This preserves the original tree.

After each accepted edit re-read the graph and recompute candidate indices.
If a stale revision or changed fit is reported, inspect the saved and live
states before editing again. Use `session.checkpoint(state, note=why)`
for edits made with native client methods. Keep an independent working
copy for competing reconstructions, using `session.fork(new_name)` or
`session.import_swc(path, name=new_name)`.

For a multi-site review use `export_trace_review` from
`atlas_agent.trace_review` with the live client, source image ID, complete
recommended SWC and site records with absolute focus and half-widths.
Atlas captures each plane with matching alternatives. Keep the report,
manifest and linked SWCs together.

## Check the complete arbor against the source

When the full channel and several volume-sized masks fit in memory, run
the following from the skill folder. This may open the verified source in
Atlas. It reads the saved snapshot without creating or editing an SWC.

```sh
uv run --script scripts/atlas_trace.py support PROJECT --branch NAME --expect-snapshot ID \
  --threshold SIGNAL --offset OFFSET --width WIDTH --distances D1 D2 D3
```

For a short report add `--summary`. Save full JSON locally for repeated
inspection of individual patches and profiles. Check
`supported_voxels_in_tree` first. If zero, no voxels inside the traced
tubes reached the threshold. Review the source, alignment and threshold
before interpreting an empty result.

Choose a raw signal level from background and shaft measurements. Offset
from the surface of the traced tubes, band width and increasing positive
distances use the saved spacing units. The tool assumes equal XY spacing.
For a relocated file supply `--image PATH`. To reuse the same full volume
for several passes in Python, call
`atlas_agent.trace_support.inspect_trace_support(volume_zyx, graph, spacing_xyz=spacing, threshold=level, offset=offset, width=width, distances=distances)`.

- Inspect bright patches leaving the union of all paths. Compare thresholds
  and scales. A face-connected signal must reach the band and can include
  other neurons. Verify each candidate in depth before assigning a parent.
  Gaps, faint fibers and clipped bands can hide continuations.
- Inspect every end, including a single-child root and isolated nodes.
  Negative distances follow the tree inward as far as the next root or
  fork. Positive distances follow the last edge straight out. Check for
  bends and a fading tip before extending or trimming. A missing sample
  has an explicit reason. It supplies no evidence of darkness.
- Recheck after edits. Zero exits alone cannot establish completeness.

## Compare possible branches at several signal levels

Use `candidates` when the first review finds many exits. It reads the same
verified full channel and needs several full-size masks and a label array.
Keep the report in a local file for analysis. Add `--summary` to omit all
individual groups.

```sh
uv run --script scripts/atlas_trace.py candidates PROJECT --branch NAME --expect-snapshot ID \
  --thresholds LOW HIGH --offset OFFSET --reach REACH --width WIDTH > candidates.json
```

Choose increasing raw thresholds. Measure all distances from the modeled
tube surface in calibrated spacing units. A connected group leaves the
offset surface, then stays outside it. The first layer of contacts must be
within reach. Distal patches are strictly beyond reach and at most
`reach + width` away. Each step must pass through a shared voxel face.
A thin band can miss a step in Z. Look at the clipping and spacing flags.

- Check which groups reach the distal band. Shallow signal may be a halo,
  a dim or bending process, or another unresolved feature. Keep it for review.
- Follow `stricter_ids` into the next higher threshold to see where signal
  separates or disappears. IDs are local to a level and this scan. Compare
  different geometries by image location. A connected group may contain
  several fibers and many plausible contacts.
- Inspect the distal peaks in context and compare several native fits.
  Use the complete tree to evaluate the attachments separately. Check
  the image across any proposed bridge. Never infer a join from a group ID.

To trace distal peaks directly, use the full report on the original
working copy and snapshot. Optionally select group IDs with
`--groups ID1 ID2`. The tool visits one peak per group per round,
larger patches first within a group. All selected peaks are included.

```sh
uv run --script scripts/atlas_trace.py seeds PROJECT --branch NAME --expect-snapshot ID \
  --candidates candidates.json --threshold LOW --independent --seed-relative --dense
```

The scan must match the source, spacing, branch, snapshot and SWC checksum.
Regenerate old reports that lack a checksum. Compare thresholds and
reaches, especially where a shaft fades near the fork.
