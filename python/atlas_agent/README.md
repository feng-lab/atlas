# Atlas Agent (Python)

`atlas-agent` is a CLI that connects to a running Atlas instance over gRPC and lets you control it via an LLM-powered streaming tool loop (OpenAI Responses API + tool-calling).

## Trace neurons with an existing agent

[Atlas Tracing](../../.agents/skills/atlas-tracing/SKILL.md) is a standalone
skill for a local agent with file and command access. It can inspect saved
projects, prepare a visual review, and use Atlas for live tracing. The skill
runs locally without a model account. For natural-language tasks, sign in
or supply an API key in the agent you use. Keep credentials out of prompts,
skills and project files. The agent can send tool results and images to its
model provider. Check your data sharing requirements before using real images.

For example, ask your agent to **open the saved project, compare the two full
trees, show the unresolved attachments and export a report with Atlas captures**.
For live work, start Atlas and identify the image and target neuron.

A repository checkout includes the skill. To distribute it separately, run
`python util/build_tracing_skill.py atlas-tracing.zip` from the repository root.
Extract the entire `atlas-tracing` folder into the host's skills directory.
The ZIP contains the tracing modules and instructions. Basic inspection and export
need only Python 3.12+. Comparisons also need NumPy and SciPy. The [live workflow](../../.agents/skills/atlas-tracing/references/live.md)
covers dependencies and numerical tools.

### Choose an agent

- [Codex](https://learn.chatgpt.com/docs/auth) supports local work with
  ChatGPT sign-in or an OpenAI API key.
- For other providers, [OpenCode](https://opencode.ai/docs/providers/)
  supports provider credentials and custom endpoints. Use `/connect` to
  configure the provider and `/models` to select a model.

Both can discover `.agents/skills/atlas-tracing/SKILL.md` in a trusted
project. Open the project in the agent and allow the local operations you
need. Check that the selected model can call tools and interpret results.
For visual review it should also accept images. Test with a non-sensitive
example before relying on a new model.

### Local commands

If using this Python package, `atlas-trace` exposes the same commands as
the skill's `scripts/atlas_trace.py`. Each command returns JSON. Install
the `tracing` extra for numerical analysis.

| Work | Commands | Needs a running Atlas |
|---|---|---|
| Inspect and share saved work | `status`, `inspect`, `trials`, `export` | No |
| Capture 3D views or compare saved trees visually | `render`, `report` | No. Starts Atlas privately |
| Create a working copy or record a decision | `fork`, `review` | No |
| Compare two working copies or selected fits | `compare`, `compare-trials` | No |
| Create a project or load another SWC | `start`, `import` | Yes |
| Check the source image | `views`, `depth`, `support`, `candidates`, `weak`, `bridge` | Yes |
| Evaluate or apply a reviewed fit | `seeds`, `repeat`, `guide`, `accept`, `attach` | Yes |

For example, inspect a saved working copy and compare it with a second
one in the same image frame. Choose the tolerance and sampling pitch in
the project's calibrated spacing units.

```sh
atlas-trace status PROJECT
atlas-trace inspect PROJECT --branch Reviewed --summary
atlas-trace render PROJECT angles --branch Reviewed --direction 0 0 1 --direction 1 0 1
atlas-trace report PROJECT trace.html --branch Reviewed --alternative Alternative "Possible crossing"
atlas-trace compare PROJECT Alternative --branch Reviewed --tolerance DISTANCE --step PITCH --max-angle DEGREES
```

Both visual commands require the saved source and an Atlas installation.
See [3D view options](../../.agents/skills/atlas-tracing/references/live.md#inspect-in-3d)
to adjust the camera, display range, rendering mode and occlusion.
For open-ended exploration use the [live scene client](../../.agents/skills/atlas-tracing/references/live.md#explore-the-live-scene)
directly. Discover controls on each loaded object and capture the current
view for depth picking. These operations work without a tracing project.
The self-contained report shows matched Atlas captures. Use `inspect` for
topology and `export` for an editable SWC without loading the image.
Use [source overlays and depth checks](../../.agents/skills/atlas-tracing/references/live.md#locate-shafts-and-check-crossings)
to distinguish branches that cross in projection. To retry a mistaken edit,
use `fork PROJECT NEW_NAME --from-snapshot ID` with an ancestor listed by
`status`. The existing working copy keeps its full history.

Use [whole-tree image review](../../.agents/skills/atlas-tracing/references/live.md#check-the-complete-arbor-against-the-source)
to inspect possible missing branches and terminal profiles. Compare
[connected signal at several thresholds](../../.agents/skills/atlas-tracing/references/live.md#compare-possible-branches-at-several-signal-levels)
to select native seed trials across the arbor. The [command workflow](../../.agents/skills/atlas-tracing/references/live.md#trace-and-review-through-the-commands)
covers evaluating fits, checking a proposed join and applying a reviewed
interval. See the [agent roadmap](../../docs/AGENT_ROADMAP.md) for migration plans.

## Chat client requirements

- Python 3.12+
- Atlas is controlled via a local gRPC server at `localhost:50051`
  - If Atlas is not running, the CLI will try to launch it from common install locations and then retry RPC discovery.
  - The agent compiles gRPC client stubs at runtime from the running Atlas installation’s `Resources/protos/scene.proto` (single source of truth; no monorepo fallback) to avoid proto drift.

## Installation

```bash
pip install atlas-agent
```

## Persistent tracing sessions

Use `TracingSession` for a reconstruction that spans agents or Atlas restarts.
Start with a single local image file and a target soma. An agent can use the
whole volume and a private SWC while sharing the same running Atlas.

```python
from atlas_agent.scene_rpc import SceneClient
from atlas_agent.tracing import TracingSession

client = SceneClient()
main = TracingSession.create(
    project, client=client, image=image_path, soma=soma_xyz, radius=radius_xy,
)
worker = main.fork("second-pass")
trials = worker.trace_seeds(seed_positions, dense_output=True)
for t in trials:
    print(t["id"], t["result"].get("rejection"), t["result"].get("seed_fit"))
```

Use native XYZ voxels and lateral voxel radii. Channel and time default to
zero. Pass `spacing=(dx, dy, dz)` at creation for a known calibration.
With equal lateral spacing this sets the default Z to XY ratio on session
fits. Otherwise the native tracer chooses its ratio. A trial can override it.

Keep the original image unchanged. The local project stores its path,
checksum and metadata alongside complete SWCs, trial inputs, native results
and decisions. Give each writer a separate branch. The name identifies a
working copy of the entire reconstruction, independent of anatomical branches.

### Review and continue

Inspect the full tree and the original signal before accepting a path.
For a faint connection, `worker.trace_to(parent_index=i, target=xyz,
radius=r, method="smart_pinned")` records a guided trial for the same review.
Add `via=[xyz1, xyz2]` to pass through reviewed landmarks in order. The
command equivalent is `guide ... --method smart_pinned --via X1 Y1 Z1
--via X2 Y2 Z2 --target X Y Z`. Acceptance applies the complete path once.
To grow paths without a host, pass `independent=True` to `trace_seeds`.
Accept such a path with `as_branch="candidate"` to get a new independent
session. To retain just a reviewed interval on the host, use
`worker.attach_trial(trial_id, parent_index=p, first=i, last=j, reason=reason)`
on a current independent trial. Indices refer to the saved native chain.
Choose the connecting edge explicitly. Both endpoints are included and
descending indices reverse the interval.

`worker.explore_seeds(seed_positions, independent=True, fit_scales=scales,
seed_radii=radii)` yields each saved trial. Compare the resulting IDs on
the same snapshot with `atlas_agent.trace_trials.compare_trace_trials`.
Use `atlas_agent.trace_compare.compare_trace_trees` on two snapshots.
Both take `tolerance`, `step` and `max_angle_degrees`. Supply `spacing_xyz`
for tree comparison. See the [interpretation guide](../../.agents/skills/atlas-tracing/SKILL.md#compare-trees-and-trials-offline).

```python
worker.review(other_id, decision="deferred", reason="Check the crossing in depth")
worker.accept(chosen_id, reason=reason, evidence=measurements)
```

Supply JSON-compatible evidence. Trials leave the tree unchanged. Acceptance
asks Atlas for a fresh proposal and compares the result, including the
attachment and fit diagnostics, with the saved trial. If the result or
tree changed, evaluate again. Separate roots on an existing tree require
`allow_disconnected=True`. Native edits made directly through the client can
be saved with `worker.checkpoint(state, note=reason)` using the returned state.
Import an existing native-coordinate SWC with
`main.import_swc(path, name="alternate")` to start a separate working copy.

```python
saved = TracingSession.open(project, branch="second-pass")
print(saved.branches(), saved.history(), saved.decisions())
graph = saved.snapshot()
paths = [[graph.xyzr[i] for i in indices] for indices in graph.paths()]
saved.export(new_swc_path)
saved.connect(SceneClient())
```

Only the last line requires Atlas. `saved.trials()` retains rejected and
unresolved fits. `saved.trial_path(trial_id)` returns native XYZR rows
including the parent at the original revision. `snapshot(snapshot_id)` and
`export(path, snapshot_id=...)` also work on earlier revisions. Each path in
the saved tree ends at a fork or tip. An isolated root yields one point.

Reconnect with the same source file on the Atlas machine. If it moved, use
`saved.connect(client, image=new_path)` to verify it and use that location for
this session. `SceneClient(launch_if_missing=False)` requires an already
running Atlas. Reconnecting creates
a new private tree with fresh live IDs and an empty undo history. The project
keeps saved checkpoints. If a connection or disk write fails during an edit,
inspect the live tree and the last checkpoint before retrying.


## Live tracing from Python

With a local image open in a tracing-enabled Atlas build, use its ID from
`SceneClient().list_objects().objects`. The Python methods use base-image voxel
coordinates and zero-based channel, time and node indices. They return protobuf
messages and propagate gRPC errors. They do not require an LLM key.

```python
from pathlib import Path
from atlas_agent.scene_rpc import SceneClient, export_trace_swc

client = SceneClient()
source = {"image_id": image_id, "channel": 0, "time": 0}
frame = client.trace_capture(**source, width=1200, height=900)
# Choose a pixel in frame.path. Use its coordinates at the saved resolution.
ray = client.trace_pick(frame=frame, x=pixel_x, y=pixel_y, threshold=threshold)
for peak in ray.peaks:
    print(peak.voxel, peak.intensity)

# After inspecting the peaks and neighboring signal, choose the attachment.

state = client.trace_create(**source, soma=soma_xyz, radius=3.0)
proposal = client.trace_preview(
    **source, version=state.version, parent_index=0,
    target=target_xyz, radius=1.0, method="smart",
)
views = client.trace_inspect(
    **source, center=review_xyz, radius=(64, 64, 20),
    slab_radius=(3, 3, 2), proposal=proposal,
)
for plane in ("xy", "xz", "yz"):
    Path(f"review-{plane}.png").write_bytes(getattr(views, f"{plane}_png"))
```

Review the three views and `proposal.chain`. If the branch follows the intended
fiber, apply the edit and export a snapshot.

```python
state = client.trace_commit(proposal=proposal)
tree = client.trace_get(
    tree_id=state.version.tree_id, expected_revision=state.version.revision,
)
export_trace_swc(tree, "branch.swc")
```

Supply `soma_xyz`, `target_xyz` and the integer inspection center `review_xyz` in
source voxels. Omit `proposal` to inspect the original signal before choosing a
target. Only the part of the proposed line inside each slab appears in orange.
For a known 3D segment, use `client.trace_probe(**source, start=start, end=end,
threshold=threshold)`. See [picking and slab coordinates](../../docs/SCENE_SERVER.md#interactive-neuron-tracing).

Choose the extension method based on what you know about the target.

| `method` | When to use it |
|---|---|
| `"plain"` | You have reviewed the straight link and want one point at the supplied position and radius. |
| `"smart"` | You have an approximate target and want the same path fitting and cleanup as the GUI. The endpoint can move. |
| `"smart_pinned"` | You have checked the target in depth. Atlas fits the path and radii while keeping its final XYZ exact. |

A pinned fit can retain more points. Its radius argument guides the fit.
If no distinct fitted path survives, review the spacing and try a different
waypoint. Older servers without this method raise an error. Use
`evaluate_only=True` to compare trials before storing a proposal.
Check the [signal along the edges](#compare-fitting-scales-and-inspect-weak-links)
even when both ends agree. For a sharp bend or fork, inspect the junction
and try tracing each side separately. Compare routes through landmarks
located in the image. Evenly spaced points on a straight line can pull a
trace onto a neighboring branch.

For either smart fit, pass `z_to_xy_ratio`
only when the Z spacing relative to XY is known and needs an override. This
affects one proposal and leaves the image metadata and GUI settings unchanged.
Each full preview request replaces the previous proposals for that tree.
To undo or redo, use
`state = client.trace_history(version=state.version, action="undo")` or
`action="redo"`. After an edit, use the returned version and read the tree again
before reusing node indices. For paged reads, pass `limit` and pin every later
`offset` to the first page's revision with `expected_revision`. SWC export accepts
a complete snapshot and creates a new file, leaving existing files untouched.

### Inspect a branch numerically

Read the original intensity values around an ordered path. Specify the
box in absolute XYZ coordinates, with enough margin for oblique sections.
The entire box must fit in the image and in client memory. The returned
`TraceVoxelBlock` exposes raw bytes and metadata without NumPy.

With NumPy installed, sample perpendicular sections at the path points.

```python
from atlas_agent.trace_sections import sample_trace_sections

block = client.trace_voxels(**source, origin=origin_xyz, size=size_xyz)
values, xyz = sample_trace_sections(
    block.as_numpy(), path_xyz, origin_xyz=block.origin,
    spacing_xyz=block.spacing, half_width=12, step=block.spacing[0],
)
# Center intensity and absolute position at the first path point.
print(values[0, 12, 12], xyz[0, 12, 12])
```

The array indexes voxels as `[z, y, x]`. Give at least two distinct XYZ
points along one path. Section pixels use trilinear interpolation and
return NaN outside the block. Keep the matching XYZ grid to locate
competing peaks. The step and voxel spacing must use the same units.
Check calibration before drawing conclusions about widths or angles.

#### Find competing peaks in a section

Inspect a section through the shaft where two branches may overlap in the
projection. Keep each candidate's XYZ so that you can fit the branches
independently and inspect them from another direction.

```python
from atlas_agent.trace_peaks import find_section_peaks

for peak in find_section_peaks(values[0]):
    seed = xyz[0, peak.row, peak.column]
    print(seed, peak.intensity, peak.prominence, peak.plateau_size)
```

Prominence measures how far the signal drops before a peak connects to an
equally bright or brighter peak in the sampled plane. A route to the edge
or missing data can reduce this value. Peaks touching either are omitted.
The function lists the most prominent peaks first and includes every peak
with positive prominence, including noise. Inspect a flat top before using
its first pixel as a seed. Check adjacent sections too. A single peak can hide two
fibers when the depth sampling is coarse.

#### Look for branches around a point

A seed on the trunk may repeatedly trace the same daughter. With the
`tracing` extra installed, look for bright exits in every direction on
several concentric spheres. A peak gives an absolute XYZ position for
an independent seed trial.

```python
from atlas_agent.trace_shells import find_shell_peaks

volume = block.as_numpy()
pitch = min(block.spacing)
for distance in (12, 24, 36):
    shell = find_shell_peaks(
        volume, seed_xyz, origin_xyz=block.origin, spacing_xyz=block.spacing,
        radius=distance * pitch, max_step=pitch,
    )
    print(shell.observed, shell.total)
    for peak in shell.peaks:
        print(peak.xyz, peak.intensity, peak.prominence, peak.plateau_size)
```

Use verified voxel spacing. Radius and maximum distance between adjacent
samples use the same units as spacing. Halving the step roughly quadruples
the number of samples. The counts show how many vertices had usable data.
Missing samples can hide an exit near the block or image boundary. On a
complete sphere, a unique highest peak uses the minimum signal as its
spill level.

Look for peaks that persist across radii. Trace back from the possible
outlets and inspect the shared path in depth. A bright peak can also be
the incoming shaft, a separate fiber or noise. The number of peaks alone
does not tell you how many branches to add.

#### Look for exits along a reviewed path

Use `find_trace_exits` to suggest seeds between known junctions. Supply
each reviewed path separately, including daughters already traced. Use
absolute XYZ voxel coordinates with radii in the same units as spacing.
For native radii in XY voxels, use `spacing_xyz=(1, 1, ratio)`.

```python
from atlas_agent.trace_exits import find_trace_exits

for offset in offsets:
    peaks = find_trace_exits(
        block.as_numpy(), reviewed_paths_xyzr, origin_xyz=block.origin,
        spacing_xyz=(1, 1, ratio), threshold=signal_cutoff,
        offset=offset, width=band_width,
    )
    for peak in peaks:
        print(peak.xyz, peak.intensity, peak.voxel_count, peak.touches_boundary)
```

The band starts at the requested distance outside the traced radii.
Foreground must connect through voxel faces from the traced volume to
the band. A narrow band can miss a step along Z. Try several offsets
and signal cutoffs. Close branches can merge at low cutoffs and faint
ones can disappear at high cutoffs. Missing image context can hide an
exit even when no detected patch touches the block boundary.

Check each candidate against the original volume. A continuation, a
nearby fiber and several seeds on the same daughter can all appear.
Inspect the fork in depth before choosing a parent or editing the tree.

### Trace from a seed

Use `client.trace_seed_preview(**source, seed=seed_xyz)` to preview a branch
in both directions from a single voxel position. Omit `version` to preview a
new tree without creating a soma. To shortlist seeds quickly, compare their
initial fits before growing a branch.

```python
seeds = [seed_xyz, nearby_xyz]
fits = client.trace_seed_previews(**source, seeds=seeds, fit_only=True)
for index, fit in enumerate(fits):
    print(index, fit.seed_fit)

# After reviewing the fits, preview one seed against the current tree.
candidate = client.trace_seed_preview(
    **source, seed=seeds[chosen_index], version=state.version,
)
```

Both methods accept `fit_only=True` without a host version or dense output.
This leaves pending proposals intact and returns only the initial diagnostics,
with no branch, proposal ID, rejection or growth statuses. For independent
full previews in one request, omit `fit_only` and optionally pass the host
`version`. Results follow input order.

A candidate without a `proposal_id` cannot be
inspected as an overlay or committed. Review the chosen candidate with
`trace_inspect` as above, then apply it with `client.trace_commit(proposal=candidate)`.
On an existing tree, if `candidate.HasField("parent_index")` is false, the
branch would form a separate root. Pass
`allow_disconnected=True` to commit only if that is intentional.

Both methods accept `seed_radius` as a starting radius in XY voxels for all
seeds in the request. Use `z_to_xy_ratio` to override the spacing ratio and
`dense_output=True` to keep the native trace samples. The fitted center is in
base voxels. The unit axis uses coordinates with Z multiplied by the ratio.

#### Try a radius from the image

Install `atlas-agent[tracing]` for NumPy and SciPy. Choose a seed on an
isolated shaft. Read a [voxel block](#inspect-a-branch-numerically) with
48 pixels of XY margin and a few Z planes on both sides. Use the same
calibrated Z/XY spacing ratio for measurement and tracing.

```python
from atlas_agent.trace_radius import estimate_seed_radius

hint = estimate_seed_radius(
    block.as_numpy(), seed_xyz, origin_xyz=block.origin, z_to_xy_ratio=ratio,
)
trials = [
    client.trace_seed_preview(
        **source, seed=seed_xyz, seed_radius=radius, z_to_xy_ratio=ratio,
        dense_output=True, evaluate_only=True,
    )
    for radius in ([None, hint] if hint is not None else [None])
]
```

The estimate uses opposing half-height edges in a short Z projection.
It can help a wide shaft start in the right direction. Atlas still fits
the actual radii along each path. A weak signal or missing edges can give
`None`. Crossings, forks and soma can mix several widths. Compare the
paths against the original planes and surrounding branches before requesting
a proposal. These trials leave existing proposals and the SWC unchanged.

#### Inspect widths on a fixed path

Use the original voxel block to measure a shaft without moving its
centerline. Choose a background intensity from nearby empty space and a
span that extends beyond both edges. Inspect one continuous path at a time.

```python
from atlas_agent.trace_profiles import sample_trace_profiles

profiles = sample_trace_profiles(
    block.as_numpy(), path_xyz, origin_xyz=block.origin,
    spacing_xyz=block.spacing, half_width=96, step=block.spacing[0] / 4,
    diameters=16,
)
sides = profiles.edge_distances(background=background_intensity)
# One row per point, one column per diameter. Convert to XY pixels
# when X and Y have equal voxel spacing.
half_widths = sides.mean(axis=2) / block.spacing[0]
print(half_widths[:, 0])  # Width along the lateral axis, divided by two.
```

Verify voxel spacing first. The first diameter is lateral in XY, along X
when the path is vertical. For an even count, the middle diameter is
perpendicular to the first within the same cross section. Check both,
especially when Z planes are far apart. The directions can turn sharply
near a vertical tangent. Consecutive repeated positions share one section.

`edge_distances` measures the first drop to half the center contrast on
each side. Supply `fraction` to inspect another level, or a separate
background value per point. A missing edge gives NaN. Keep that side
missing instead of mirroring the other. Inspect `profiles.values` for
overlapping peaks and saturation. The apparent width can reflect blur,
a nearby fiber or an off-center path. Review radius edits on an
[independent copy](#explore-alternatives-in-parallel) before applying them.

#### Compare fitting scales and inspect weak links

If a good seed stops early, try a wider model on the same native image.
`fit_scale` changes the fitter throughout growth, including the distance
between segments and the radius used in its score test. A larger model can
bridge disconnected shafts or cut across a bend. Keep the original trial.

```python
from atlas_agent.trace_sections import trace_edge_minima

for scale in (1, 1.5, 2, 2.5):
    branch = client.trace_seed_preview(
        **source, seed=seed_xyz, fit_scale=scale, z_to_xy_ratio=ratio,
        dense_output=True, evaluate_only=True,
    )
    points = [(n.position.x, n.position.y, n.position.z) for n in branch.chain]
    if len(points) >= 2:
        minima, locations = trace_edge_minima(
            block.as_numpy(), points, origin_xyz=block.origin,
        )
```

Use a block covering the path. Entry `i` gives the weakest interpolated
intensity between points `i` and `i + 1` and its absolute XYZ location.
NaN means the edge lacks complete data. Inspect dips between bright nodes
in the original planes and transverse sections. A dip can also indicate
a curve that needs another point. Compare the competing routes and their
connections before choosing one. For a wider fit, omit the host version
and [review the attachment separately](#join-branches-traced-in-any-order).

When comparing a crop with the full image, try `seed_relative=True` on
both independent previews. Supply the seed in each image's coordinates.
Atlas fits and grows the branch around the seed's integer voxel and
returns the path in the input image's coordinates. Keep enough context
in the crop for the entire fit and trace. The default uses image coordinates
throughout. When the paths diverge, check both against the voxels before
accepting a join. A reproducible path can still cross a gap.

#### Review weak connections across a tree

Use a complete `trace_get` snapshot and raw voxels covering its edges.
Choose `threshold` in the source image's intensity units using nearby
background and faint shafts. The helper checks the interpolated signal
between nodes, including edges whose endpoints are both bright.

```python
from atlas_agent.trace_sections import find_weak_trace_regions

positions = [node.point.position for node in tree.nodes]
points = [(p.x, p.y, p.z) for p in positions]
edges = [(n.parent_index, n.index) for n in tree.nodes if n.HasField("parent_index")]
regions = find_weak_trace_regions(
    block.as_numpy(), points, edges, origin_xyz=block.origin, threshold=threshold,
)
for region in regions:
    print(edges[region.weakest_edge], region.minimum_xyz, region.minimum)
    print([points[i] for i in region.anchor_indices])
```

Edges are grouped through shared dim nodes. A node reaching the threshold
separates neighboring groups and serves as an anchor. Inspect the image
around each group. For two anchors, [check for a nearby bend](#check-whether-a-weak-join-follows-a-bend).
Groups with more anchors merit junction review. Those with fewer can
include fading tips. A long edge can span several dips, and an off-center
trace can cross a dark voxel on a continuous branch. No edits are made.

#### Compare independent paths

Compare traces from different seed locations, including a path that arrives
from the opposite direction. Use the same image coordinates, spacing and
radius units. Follow a single path through the tree for each input. Include
the parent point when comparing extensions from `trace_preview`.

```python
from atlas_agent.trace_spans import match_trace_spans

def xyzr(preview):
    return [(p.position.x, p.position.y, p.position.z, p.radius)
            for p in preview.chain]

for span in match_trace_spans(
    xyzr(first), xyzr(second), spacing_xyz=(1, 1, ratio),
    tolerance=distance_limit, step=sample_spacing, max_angle_degrees=angle_limit,
):
    print(span.arcs[[0, -1]], span.max_distance, span.max_radius_ratio)
```

Each row pairs distances along the two paths from their respective starts.
With the spacing above, distances use XY voxel units. A decreasing second
column means the paths run in opposite directions. The largest radius ratio
is one for equal radii. It measures disagreement independently of position.

Use at least two points and omit repeated consecutive positions. The helper
pairs mutually nearest samples and skips ambiguous visits to a folded
path. It checks separation and direction between samples too. Try finer
spacing to check a short match. Shallow crossings and closely parallel
fibers can agree for a stretch. Inspect the unmatched ends, nearby branches
and raw signal before treating a shared stretch as the same fiber.

#### Check a candidate against a reviewed route

Use `covers_trace_path` to find trials containing an entire reviewed stretch,
even when the seed trace continues beyond it or runs in reverse. Supply two
ordered XYZ paths in base voxels. For an attachment, include the proposed
parent first if you want to check the connecting edge too.

```python
from atlas_agent.trace_spans import covers_trace_path

matches = covers_trace_path(
    candidate_xyz, reviewed_xyz, spacing_xyz=(1, 1, ratio),
    tolerance=distance_limit, step=sample_spacing,
)
```

Both distances use the units of the spacing. Consecutive identical
positions count once after scaling. Each path needs at least two distinct
positions. The check follows one contiguous section of the candidate,
retaining every corner. A finer step can reveal a match missed with coarse
sampling. Check the parent, image support, radii and any extra geometry
separately before accepting a branch.

#### Locate a possible fork from a seed

A trial can follow the parent well past the fork. Its closest point to
the parent may lie far along that shared stretch. With the original seed,
inspect the approach in both directions along the trial.

```python
from atlas_agent.trace_approach import sample_trace_approach

profile = sample_trace_approach(
    candidate_xyz, parent_xyzr, seed_xyz,
    spacing_xyz=(1, 1, ratio), step=sample_spacing,
)
i = profile.first_contact
if i is None:
    nearest = profile.distance.argmin()
    print("Closest approach with a gap", profile.distance[nearest])
elif i == profile.seed_index:
    print("Try a seed farther out on the daughter")
else:
    print(profile.candidate_xyz[i], profile.parent_xyz[i], profile.parent_arc[i])
```

Use ordered XYZ voxel positions and a single possible parent path.
Each edge must increase the cumulative length in floating point. If a
trial repeats a position at that precision, inspect the vertices and
their radii before using a simplified copy for centerline analysis.
Parent radii and sample spacing use XY voxel units with the spacing
above. Contact means that a sampled center lies within the radius at its
nearest parent centerline position. Inspect the full distance and radius
profiles, especially when the fibers separate again. Check another seed,
the image in depth and the other outgoing arm before choosing a join.
Compare nearby parents independently. Even several fits can start on
the same neighboring fiber or cross a gap earlier along the route.
Leave the branch open when none of the proposed joins is convincing.

#### Check whether a weak join follows a bend

Keep tracing on the original image. For a numerical check, choose one point
on each side of the dip and use [raw voxels](#inspect-a-branch-numerically)
from the same image, channel and time. With `atlas-agent[tracing]` installed,
compare a straight join with a route that can follow a nearby bend.

```python
from atlas_agent.trace_connection import inspect_trace_connection

for distance in (shaft_radius, 2 * shaft_radius):
    check = inspect_trace_connection(
        block.as_numpy(), [before_xyz, after_xyz],
        origin_xyz=block.origin, spacing_xyz=(1, 1, ratio), radius=distance,
    )
    print(check.endpoint_signals, check.direct_minimum, check.supported_minimum)
    print(check.bounds_clipped, check.path_xyz)
```

Here `ratio` is the tracing Z/XY spacing ratio and distances are in XY
voxel units. The radius limits how far this check can look from the straight
line. It has no effect on seed tracing. If `bounds_clipped` is true, the
block omits part of the search box. Request more voxels where available
before interpreting a low value.

Both minima use raw intensity. The dimmer endpoint limits the best possible
score. A higher `supported_minimum` means a route avoids some of the dip.
Look at `path_xyz` in depth. It can run through a neighboring fiber, and two
competing joins can share the same detour. Check intermediate points on
each proposed branch separately. The returned voxel path is evidence for
review. Keep the fitted geometry and radii for editing.

### Join branches traced in any order

Use `client.trace_reroot(version=state.version, node_index=i)` to make node
`i` the root of its component without changing geometry. Choosing the current
root leaves the revision unchanged. To join two separate components of the
same SWC, call
`client.trace_connect(version=state.version, parent_index=p, child_index=c)`.
Atlas reroots the child component at `c`, adds one edge from `p` to `c`, and
keeps the parent component's root. Both calls use explicit indices and return
the resulting `TraceState`. Read the tree at that revision before choosing
more indices.

### Explore alternatives in parallel

For one-step trials, pass `evaluate_only=True` to `trace_seed_previews`,
`trace_seed_preview` or `trace_preview`. These calls return full paths without
replacing any pending proposals. Preview the chosen path again and check the
geometry and attachment before committing. The image view and camera remain shared.

Give each writer its own SWC for longer experiments. Read each returned version
before choosing indices. Copies start hidden and unsaved. Keep their IDs for
review and explicitly remove only the working copies you no longer need.

```python
worker = client.trace_duplicate(version=tree.state.version)
trial = client.trace_get(
    tree_id=worker.version.tree_id, expected_revision=worker.version.revision
)
```

To review a possible multi-node soma, inspect the component containing a known
node. The helper follows connected radii from its largest node. Check the
reported ties and exits against the image. If all nodes qualify, the radius
rule provides no boundary.

```python
from atlas_agent.trace_soma import soma_candidates

region = soma_candidates(trial, anchor_index=known_index)
print(region.peak_indices, region.candidate_indices, region.exit_edges)
# Set only those types confirmed after review.
worker = client.trace_update_nodes(
    version=trial.state.version,
    updates=[{"index": i, "type": 1} for i in confirmed_indices],
)
```

A batch can also set `position=(x, y, z)` and `radius` per node. Use
`trace_detach(version=..., indices=...)` to cut incoming edges, and
`trace_delete(version=..., indices=...)` to remove precisely those nodes.
Both operations retain surviving children as roots when their parent link is cut.

After reviewing the donor's direction and the destination's attachment site,
copy just the approved subtree. Both trees must use the same voxel coordinates.
The donor root and every descendant are copied. Avoid including a shared
trunk twice. The destination gets a single undo step.

```python
updated = client.trace_copy_branch(
    version=tree.state.version, parent_index=attachment,
    donor_version=worker.version, root_index=reviewed_branch_root,
)
```

### Attach points from several reviewed traces

Use `trace_append_nodes` when the reviewed geometry is already in memory.
In this example a new fork attaches to an existing node, then both daughters
start from the first point of the batch. All positions are absolute XYZ.

```python
updated = client.trace_append_nodes(
    version=tree.state.version,
    nodes=[
        {"parent_index": attachment, "position": fork_xyz, "radius": 4.0},
        {"batch_parent_index": 0, "position": left_xyz, "radius": 2.5},
        {"batch_parent_index": 0, "position": right_xyz, "radius": 2.0},
    ],
)
tree = client.trace_get(
    tree_id=updated.version.tree_id, expected_revision=updated.version.revision
)
```

Use exactly one parent field per point. Existing indices refer to the input
revision. Batch indices are zero-based and can only refer to earlier points.
Atlas checks the entire batch before editing and preserves the supplied
geometry. Review the connecting segments first. Undo reverts the whole batch.

### Review alternative connections

Keep one recommended tree. For each disputed site, change only that site on a
separate copy. Describe the evidence for both choices and what remains uncertain.
Use complete `trace_get` snapshots for `tree` and `other_tree` below.

```python
from atlas_agent.trace_review import TraceAlternative, TraceReviewSite, export_trace_review

site = TraceReviewSite(
    title="Which attachment?",
    reason="The diagonal stays bright across successive depth sections.",
    radius=half_widths_xyz,
    focus=voxel_xyz,
    alternatives=(TraceAlternative(
        "Lateral connection",
        "A reverse seed followed a weaker bridge. Its ownership is uncertain.",
        other_tree,
    ),),
)
export_trace_review(
    "review", client=client, **source, source=image_label, recommended=tree, sites=[site]
)
```

Supply `image_id`, `channel` and `time` in the `source` dictionary. Set
the integer XYZ half-widths around the focus to include both ends of every
changed edge. Use `slab_radius=(0, 0, 0)` for single slices. A site may
have no alternative. Freeze choices before supplying a separate
`reference=` tree in a benchmark.

Open `review/index.html` offline to compare the source and overlays on
each plane. Atlas captures the images and the client checks for identical
source PNGs across choices. Keep the page with its linked SWCs and
`review.json` manifest. The page contains source imagery.

## Configuration

The following settings apply only to the built-in `atlas-agent` chat loop.
The standalone tracing skill and `atlas-trace` do not read them.

- `OPENAI_API_KEY` (required)
- `OPENAI_BASE_URL` (optional) if you use a non-default endpoint (OpenAI-compatible providers)

Examples:

```bash
export OPENAI_API_KEY="..."
```

```bash
export OPENAI_API_KEY="..."
export OPENAI_BASE_URL="https://your-openai-compatible-endpoint/v1"
```

## Basic usage

Run the CLI (it starts a simple console UI by default):

```bash
atlas-agent
```

Optional: use the plain REPL (no styling; helpful for debugging or very limited terminals):

```bash
atlas-agent --plain
```

Phases (adaptive, default):

- Planner: may run first to produce/refresh the plan (read-only tools + `update_plan` only).
- Executor: performs the actual work (full tool access).
- Verifier: runs only if Executor made Atlas changes (read-only verification + `update_plan`), and produces the final answer.

Screenshots (optional)

- Some steps are best verified visually. The agent can render a screenshot image for verification.
  - For current scene state (preferred): `scene_screenshot`
  - For animation-at-time verification: `animation_render_preview`
- On startup, the CLI asks once per session for consent to use preview screenshots for verification.
  - Default is allow (press Enter), but you can deny and the agent will fall back to human-check steps for visual requirements.
  - You can toggle later in the REPL with `:screenshots on` / `:screenshots off`.

Common options:

- `--model` to choose the LLM model
- `--reasoning-effort low|medium|high|xhigh` to control how much deliberate reasoning the model uses (when supported by your model/provider)
- `--reasoning-summary auto|concise|detailed` to control whether/how a high-level reasoning summary is streamed (when supported by your model/provider)
- `--text-verbosity low|medium|high` to control assistant output verbosity (when supported by your model/provider)
- `--max-rounds N` to control how many tool-loop rounds the Executor is allowed to run in one turn (`0` = unlimited)
- Resume replay: reasoning summaries are included by default; pass `--no-replay-reasoning-summary` to disable.
- `--web-search off|cached|live` to expose the Responses API built-in `web_search` tool
  - `cached`: provider cached content only (no live internet access)
  - `live`: allow live internet access (provider-controlled)
  - Requires the Responses API. If you force `--wire-api chat` (or your provider forces a fallback), web search is not available.

Notes:

- Atlas install location is discovered from the running Atlas RPC server. If Atlas isn't running, the CLI attempts to launch it from common install paths, then re-tries RPC.

## Docs + Long Sessions

- Atlas ships markdown docs inside the app bundle. The agent can search and read them at runtime via `docs_search` / `docs_read` / `docs_list`.
- Each user turn starts with a small Supervisor step that produces a short `TASK BRIEF` (stored in the session log). Downstream phases follow this brief to reduce intent drift in long sessions.
- The chat runtime maintains a compact “Session Memory” summary so long conversations remain stable even when raw history exceeds the model context window.
  - Memory compaction is built-in and not tuned via CLI flags or environment variables.
  - In the REPL: `:memory` shows the current memory summary.
- If a provider rejects a request due to context length, the runtime performs **checkpoint compaction**:
  - It compacts older within-turn tool-loop context into a short “CONTEXT CHECKPOINT” summary and retries.
  - It may also compact proactively when the estimated prompt budget is approaching the model’s effective input budget.
  - Model token budgeting prefers provider model metadata when available (total context window and max output tokens) and derives an effective input budget; it falls back to conservative model-name guesses only when the provider does not expose token limits.
  - If needed, it then falls back to trimming the oldest non-essential items.
  - The full session log on disk (`session.jsonl`) is never truncated; the checkpoint is only for prompt-budget resilience.
- Sessions are persisted on disk as a single append-only JSONL log (`session.jsonl`) containing:
  - domain events (plan updates, memory updates, verification policy/evidence, consent/meta),
  - transcript entries (user/assistant),
  - tool call events (args + results/summaries),
  - per-call LLM stats (prompt budget estimates + provider-reported token usage when available),
  - reasoning summaries (phase-level).
  - `--session <id-or-path>` to resume a previous session
  - `--session-dir <path>` to choose where sessions live
  - In the REPL: `:session`, `:resume`, `:brief`, `:plan`, `:memory`, `:budget`
- Default session location when `--session-dir` is omitted:
  - macOS/Linux: `$XDG_STATE_HOME/atlas_agent/sessions` if set, otherwise `~/.atlas_agent/sessions`
  - Windows: `%APPDATA%\\atlas_agent\\sessions`
- How to resume if you didn’t set anything explicitly:
  - Use the session id printed at startup: `atlas-agent --session <session_id>`
  - Or copy/paste the on-disk path from the REPL command `:session` (you can pass a session dir or a `session.jsonl` path)
  - Or use `:resume` to pick from existing sessions interactively (no copy/paste)
- Resume UX: when resuming an existing session (via `--session` or `:resume`), the CLI replays the saved session history to the terminal:
  - all transcript messages (user + assistant),
  - reasoning summaries (phase-level) by default (disable with `--no-replay-reasoning-summary`),
  - a one-line summary of each tool call,
  - the current plan (latest `update_plan`).
- Auto-retrieval (context-window resilience): when the user says “resume/continue/last time”, the runtime injects a small “Auto-retrieved context” block derived from the session log (recent tool calls + matching transcript entries).
  - This is intentionally a small excerpt; when more detail is needed, the agent can call `session_search_transcript` or `session_search_events`.
  - `session_search_transcript` / `session_search_events` support paging via `offset` + `max_results` and can return newest-first with `reverse=true`.
- The runtime streams a first-person “Reasoning summary” while the model thinks. This is a high-level summary (not chain-of-thought).

## Camera walkthroughs and waypoint splines

Atlas camera animation supports both:

- **First-person walkthroughs** (“fly/drone inside the object”): the agent turns natural-language motion into a small set of motion segments (local moves + yaw/pitch/roll) and writes camera keys.
- **Guided waypoint splines** (explicit waypoints): the agent solves keys from bbox/world waypoints and evaluates them as a spline.

Prompt patterns that work well:

- First-person walkthrough:
  - “Create a 12s first-person walkthrough: start outside the volume, fly forward into it, then yaw right while slowly ascending. Keep it smooth; no snap turns.”
  - “Do an interior fly-through; it’s OK if the object goes out of frame.”
- Guided waypoint spline:
  - “Make a 10s guided fly-through with 3 waypoints: outside the front face → inside the center → near the top-right corner. Look at the bbox center throughout. Use bbox fractions for waypoints so it works across datasets.”

Implementation notes:

- Camera interpolation method selection is currently disabled for RPC/agent use. Camera path tools rely on the default `Center` mode and achieve smoothness by writing appropriate camera keys.
- For interior shots, the agent disables the “keep object fully visible” constraint (`keep_visible=false`) so the camera can move inside.
- When the user provides explicit waypoints, the agent uses waypoint tools; when the user describes motion in words, the agent uses walkthrough segments.

Help:

- Console: `atlas-agent --help`
- Module: `python -m atlas_agent --help`

## Development (monorepo)

If you are working inside the Atlas repo:

```bash
pip install -e python/atlas_agent
```

Or run from source by setting `PYTHONPATH` to include `python/atlas_agent/src`.
