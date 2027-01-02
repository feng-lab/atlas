# Neuron tracing studies

This record covers development experiments, including trials that required
specimen-specific scripts. See the [tracing roadmap](TRACING_ROADMAP.md)
for the reusable workflow and its acceptance criteria.

- [Gold166 inputs and calibration](#starting-point)
- [Scoring a pair of SWCs](#scoring-a-pair)
- [Comparing branches with different terminal extents](#branches-with-different-terminal-extents)
- [Whole-neuron reconstructions on slice15](#whole-neuron-study-on-slice15)
- [Independent whole-neuron reconstructions on Gold166](#whole-neuron-study-on-gold166)
- [Blind synthetic trial and full-volume review](#blind-synthetic-trial-and-full-volume-review)
- [Withheld branches in a complete arbor](#withheld-branches-in-a-complete-arbor)
- [Whole-neuron trial with the portable skill](#whole-neuron-trial-with-the-portable-skill)

## Starting point

The local [BigNeuron](https://www.nature.com/articles/s41592-023-01848-5) Gold166 copy contains
164 files in 19 collections. One pair has identical dimensions, voxel type and decoded bytes.
Both copies and all annotations on the same signal belong in one evaluation group.

| Input | Files | Initial audit |
| --- | ---: | --- |
| V3DPBD, unsigned 8-bit | 157 | 155 complete, two short streams |
| V3DPBD, unsigned 16-bit | 5 | Five complete |
| V3DRAW, unsigned 8-bit | 2 | Both complete, both larger than 4 GiB |
| ANO | 331 | Image and SWC links, including repeated entries, stale paths and two unresolved SWC references |
| SWC | 329 | Candidate traces. Establish provenance before treating any as ground truth. |

## 1. Image and project import verified

Atlas now reads the [Vaa3D stacks and project links](USER_GUIDE.md#42-images) directly.
The native reader matched the reference SHA-256 values for all 162 complete images
(40,234,460,856 bytes) and all 652 sampled regions, including the two large raw files.
Independent packet counts and Atlas both find that `1201_01_s10mm_ch2.tif.v3dpbd` ends
12 voxels early and `slice12_4to51_ch2.tif.v3dpbd` ends 14 early. Exclude them until
complete copies are available. Keep the known-bad inputs as negative tests.

**Reference pitfall.** For complete compressed stacks, read the whole decompressed buffer
in one call with Fiji's Vaa3D Reader 2.0.3. Splitting a read inside a group of differences
can change the predictor for the next group. For example, packets `00 0a 25 55 01`
should yield 10 through 15. Reading two bytes then four produces 12 for the final value.
Using 1 MiB reads changed 60 of the 155 complete 8-bit hashes. The five 16-bit hashes
and both development cases were unchanged.

On the development Mac, the first Python crop of 64 × 64 × 16 voxels at the far end
of the largest compressed stack took 3.20 s including validation and indexing.
The median of 25 repeats was 3.19 ms. Process peak RSS rose from 95.6 to 100.6 MiB
through the series. Switching compressed files can require rebuilding the index.

Across 331 ANO projects, 311 had complete image data and readable links, seven referenced
the short images, two had unresolved SWC links and eleven linked trees with repeated node
IDs. Fourteen stale absolute references resolved beside their projects. The opt-in
`ZVaa3DProjectTest.Gold166References` uses `ATLAS_GOLD166_DIR` to check this local snapshot's
links and SWCs. The full voxel comparison is a separate check.

**Registration.** Preserve XYZ values. An asymmetric fixture checks the origin, fractional
positions and a known image landmark. Of 329 SWCs, 312 have valid structure and a complete
image. Removing identical numeric copies leaves 308 candidate tables on 160 distinct signals.
Of these tables, 285 fit voxel-center bounds unchanged and 255 fit after subtracting one.
Both conventions fit 253. Bounds alone cannot establish the coordinate convention.
Flag the 502 outlying points for review without clipping or shifting the source data.

Only 47 complete files have per-image spacing notes, including one estimate. Another 75
rely on collection-level notes. Track the source of any calibration used for scoring.
Keep both development cases in voxel units until the frog collection's centimetre values
and the Cambridge series identifier can be verified.

**CLI checks.** For `Recon112012no2-2` and `Series017`, dense Auto Trace, a seeded trace
and extension on an existing branch each produced the same SWC bytes from native V3DPBD
as from losslessly converted V3DRAW. Dense tracing yielded 525 and 239 nodes respectively,
both with five roots. Reseeding an existing branch can change node order without changing
the graph. No reference tracings were supplied to the tracer.

## 2. Image-only Auto Trace baseline

The development pilot covers 12 images from six collections, two per collection.
Ten are 8-bit and two are 16-bit. The split leaves 48 more images from the same
sources for development and reserves 102 images (101 unique signals) from other
acquisition groups. The two short files stay excluded. Keep the split, file hashes,
target rule, candidate versions and calibration sources in a private evaluator manifest.

Run full-volume Auto Trace at level, channel and time zero, without a seed or reference
crop. The target is every visible neuron. Use the per-image Z/XY ratio where documented
(eight stacks), otherwise assume one for tracing. Save the command, configuration,
wall time and peak resident memory. Freeze the SWC and verify its checksum before scoring.
Do not give the tracer or agent ANOs, original filenames, reference overlays or scores.

### Scoring a pair

Run the [offline scorer](../util/benchmark/score_tracing.py) from the repository root.
NumPy and SciPy are only needed for evaluation.

```sh
uv run --no-project --with numpy --with scipy python util/benchmark/score_tracing.py reference.swc prediction.swc --tolerance 2
uv run --no-project --with numpy --with scipy python -m unittest util.benchmark.test_score_tracing
```

Use seven-column SWCs in the same coordinate frame. By default distances are in voxels.
For a calibrated pair, pass `--spacing X Y Z` and a tolerance in the same physical units.
The original distance score preserves XYZ and ignores radius. Precision measures the fraction of predicted
length within tolerance of any reference segment. Recall reverses the comparison. Intersect
each edge with the neighborhoods of nearby segments and take the union of covered intervals.
This avoids dependence on node sampling density. A missing denominator gives JSON `null`.
F1 is zero if only one tree has positive length and undefined if neither does.

Match degree-one tips only if each is the other's unique nearest tip within tolerance.
Count tip pairs connected in both trees, split in the prediction or joined in the prediction.
Within shared components with at least four matches, compare how internal edges partition
the matched tips. This detects wrong turns at a crossing even when all centerlines coincide.
Always report the number of matched tips and the subset supporting partition comparisons.
Zero disagreements with no corresponding tips provide no evidence about connectivity.

Use `--tip-routes` to compare root paths for all these matches and list
unmatched SWC tip IDs on each side. Check the roots before interpreting
the scores. A degree-one root counts as a tip and its own path has zero
length. Review unmatched tips in the image. A tie or a difference in
terminal extent can prevent a match even on the correct branch.

When a crossing can change which branch leads to a destination, add
`--route REFERENCE_ID PREDICTION_ID` for each reviewed landmark pair.
Use SWC node IDs from the files being scored. Internal nodes work when
endpoints are uncertain. Each result measures coverage along the two
paths from their respective component roots. Check root and landmark
distances first. Rerooting can change these paths, and geometric
coverage alone does not measure traversal order. Report each route
separately because the paths can share a trunk.

If the roots differ, use the image to locate the same shaft point in
both trees before scoring. Add `--route-from REFERENCE_ID PREDICTION_ID` to
`--route` or `--tip-routes` to start all paths at those SWC nodes. This
leaves the files, tip matches and whole-tree scores unchanged. Check the
reported start distance and connectivity. A destination disconnected
from either start has no route score. A long shared trunk can dilute
a local difference, so record the chosen starts with the results.

For an isolated fork, add `--fork`. The scorer tries all six assignments of the
three paths between the junction and the tips, maximizing mean path F1. Report
the junction distance, weakest path and any assignment ambiguity. A missing arm
or disconnected tree must remain visible in the results even when there is no
three-way assignment. Check soma orientation separately because the metric ignores
root direction.

### Branches with different terminal extents

Run the [branch comparison](../util/benchmark/score_arbor.py) on the same pair.
Use the reported SWC node IDs in the report to locate disagreements in each input.

```sh
uv run --no-project --with numpy --with scipy python -m util.benchmark.score_arbor reference.swc prediction.swc --tolerance 2
uv run --no-project --with numpy --with scipy python -m unittest util.benchmark.test_score_arbor
```

1. Follow each unbranched path between tips and junctions. Sample its
   centerline at equal intervals of at most half the tolerance, in scaled
   XYZ units. A point can match only one nearby branch, with the nearest
   sample mapping back to the original branch. Require a continuous run
   spanning twice the tolerance on both paths in each direction. Repeat at
   several distances. Short or crowded paths may lack usable evidence.
2. Use one landmark per supported branch pair. A long path can match
   multiple fragments. Check the endpoint IDs of unsupported branches,
   then count landmark pairs connected in both trees, split or joined.
3. Within each pair of connected components, compare how each junction
   divides the landmarks among its incident directions. Require at least
   three represented directions. Report matching partitions and their
   junction distances separately. One junction can participate in several
   groups if the other tree is fragmented. Three landmarks alone can locate
   a fork but cannot distinguish alternative internal splits.

This is a sampled diagnostic. Spatial agreement can link unrelated fibers.
A change to one route can alter the partition at several junctions. Counts
are conditional on matched stretches and do not measure whole-neuron accuracy.

Pass `--soma-type 1` only when both files have reviewed type-1 soma labels.
Omit soma junctions and edges touching a soma from spatial matching while
retaining the original connectivity. A direct soma-to-tip edge then has
no samples. Never join separate components based on labels or proximity.
Use `--radii` when both SWCs give meaningful radii in the same units.
Compare positive, interpolated radii along supported runs in each direction.
`--spacing` scales coordinates only. Check transverse image profiles before
interpreting a radius difference.

### Development results

All 12 dense runs produced valid SWCs. Compare each with every eligible distinct version
(22 total), take the median for each image, then the median across images. Use unshifted
voxel coordinates. The primary tolerance of two voxels and the sensitivity checks are
descriptive choices, without an established biological acceptance threshold.

| Tolerance | Precision | Recall | F1 |
| --- | ---: | ---: | ---: |
| 1 voxel | 0.279 | 0.392 | 0.274 |
| 2 voxels | 0.537 | 0.698 | 0.517 |
| 4 voxels | 0.699 | 0.858 | 0.732 |

At two voxels, only four of 22 comparisons, spanning two images, supported internal
splits using matched tips. Five reference files consist of separate unbranched paths. Treating
identical positions as connected would turn 1,398 components into nine. Keep the original
links and flag these files for review. Coincident endpoints can also belong to different
neurons. Across the collection, 85 of 147 paired targets have a sorting header naming the
other version as a source. No pair has verified independent human authorship.

At the same distance, 17 of 22 pairs across 11 images had enough shared
branch stretches to form a junction partition on both sides. Fourteen pairs
had at least one identical partition. The two checks ask different questions.
A comparable junction needs three directions, while a tip split needs four tips.

Among the ten pilot images with two annotation versions, eight pairs differed
in junction count and four in component count despite a median centerline F1
of 0.979. None of the 49,591 nodes in the 22 versions was labeled type 1.
Of these nodes 38,281 had radius exactly one. Keep soma and width validation
separate from this comparison.

The largest pilot stack (2048 × 2048 × 140) took 167 s and 6.2 GiB peak RSS in dense mode.
The [blocked tracer](Atlas_Blocked_Auto_Trace.md) visited all four blocks, took 181 s and
peaked at 7.5 GiB. F1 at two voxels was 0.382 dense and 0.359 blocked. This single pair
does not establish the memory crossover for larger volumes.

## 3. Measure what the agent adds

Two exploratory runs used the smallest dense tree by node count at each bit depth.
Separate agents received the anonymized signal, calibration metadata and dense output.
Each had four minutes to inspect and correct the SWC with Atlas Python image access.
The 8-bit edit added two arms and raised two-voxel F1 from 0.505 to 0.539. The 16-bit edit
bridged fragments and restored a branch, raising F1 from 0.816 to 0.844. Both improved
precision and recall against every available version at all three distances. These are
selected development examples. The evaluator and agents shared a machine and no human
reviewer adjudicated the edits.

### Live tracing pilot

The [Scene RPC](SCENE_SERVER.md#interactive-neuron-tracing) lets an agent inspect a
volume and extend one tree without a prior reconstruction. Use a second view or a
depth slab to test possible connections before attaching a branch. The agent chooses
the parent, depth and waypoint. It can accept the straight segment, inspect a fitted
alternative, or leave the location unresolved.

On a synthetic crossing the dimmer target and brighter distractor peak at Z 40 and 88.
Replaying the previous image-only waypoints as straight segments reproduced the target
centerline. Fitted segments gave 0.975 F1 at one voxel and 1.000 at two. All four endpoints
and the internal split matched. Neither path overlapped the distractor at two voxels.
This tests execution with known waypoints. It does not measure independent target selection.

On a three-channel, 2014 × 4890 × 99 stack, an image-guided pilot followed a soma and
seven waypoints on one thick trunk in Channel 2. Depth probes and clipped views separated
the trunk from a near fiber. The reference was available for channel and coordinate
checks and for evaluation. Waypoints came from the rendered image and probes.

The stack reports unit spacing. The 31 source files suggest a Z/XY ratio of 5.047.
Weighting Z by that estimate, the share of the proposed length within five XY voxel
units of the reference was 83.8% for straight segments, 69.4% for default fitting and
75.1% with the inferred ratio supplied to the fitter. At unit weighting all three
measured 95.8%. Only about 1% of the reference was covered. The thick trunk and this
sensitivity to calibration limit what can be inferred about thin branches.

With the same seven fixed parent and target pairs in both orders, median preview times
were 758 and 760 ms at unit spacing and 105 and 106 ms with the inferred ratio.
The native fitter restricts the Z search at high anisotropy. Use independently
supported spacing, since that restriction can also exclude a legitimate path.

### Independent branch trial

A fresh agent received the same open channel and a screenshot centered on another
part of the cell. The task identified the soma and the upper-left branch by appearance.
The agent used saved-view pixel probes and local XY, XZ and YZ slabs to place 25 nodes
with straight extensions in about 103 seconds. It had no reference coordinates, SWC or
earlier trace. The two tips mark the edge of the view. The trace was frozen before scoring.

For evaluation, project the soma and two tips to the closest reference edges. Follow
both reference paths from the projected start to the projected tips. Their last common
node gives an independent check on the proposed split. Both spacing choices found the
same reference fork, within two XY voxel units of the proposed one.

| Five-unit tolerance | Agent length near matched paths | Matched path length near agent |
| --- | ---: | ---: |
| Unit spacing | 96.6% | 94.6% |
| Estimated Z/XY of 5.047 | 91.9% | 89.1% |

At the estimated spacing, proximity to each corresponding path was 84.6% on the stem,
98.4% on the left arm and 95.1% on the upper arm. At two units, only 51.4% of the total
proposed length matched. The stem includes saturated signal and the spacing remains
uncertain. Endpoint matching selects a local comparison after the trial. The trace
covered only 2.1% of the full reference at five units. The result tests a particular
branch choice, with no score for missing side branches, radii or human performance.

### Seeded branches on the real trunk

A local fit can screen several positions before growing a branch. On the same
stack, 15 neighbors with identical raw intensity produced substantially different
traces. An optional initial radius guided the fit on the thick trunk. We kept the
usual growth and radius refinement. The comparison used the previously selected
route, dense samples and a five-unit tolerance, weighting Z by 5.047 for scoring.
We counted reproductions of that particular route at 90% length precision and
coverage. A path down another arm may still contribute to the correct tree.

| Z/XY used by the fitter | Usual initialization | Radius hint of 12 XY voxels |
| --- | ---: | ---: |
| 1 from the file | 6/15 | 15/15 |
| 5.047 inferred from source images | 0/15 | 0/15 |

### Evaluate the assembled tree

A seed trace can run from one arm of a fork into another. The trunk can join
the interior of this path later. Verify the final components, soma root, junction
location and coverage of each arm independently of the order of the edits.
The native tracer can attach one end and leave another component separate.
Inspect the gap in depth before connecting components.

In a synthetic fork with an unrelated fiber crossing in projection, all eight
trials finished with a single fork and three tips. Some needed an explicit join
to the soma or a change of root. No sample reached the unrelated fiber.

On the real stack, transverse signal measurements led to a seed on the thinner
arm. We compared three orders with both native and resampled points against the
same two local paths extracted from the known reference. With the original trunk
seed first and resampled output, the junction offset was 9.80 XY voxel units.
With the thinner arm first and native samples it was 1.36. Whole-fork F1 at five
units was 0.986 and 0.988 respectively. These results use estimated Z weighting
and cover only a small part of one neuron.

Moving the seeds by one voxel in opposite directions gave 18 more trials.
Two first traces did not attach to the soma. Two attached second traces stopped
early. We recovered these four cases by retaining the useful paths, adding the
trunk where needed and extending incomplete tips. On three short paths the
affected arm's F1 rose from about 0.57 to above 0.99. All three stopped at the
same location, so they represent one recurring failure.

Use `compare_paths` in `util/benchmark/score_tracing.py` to compare XYZ chains
from multiple full seed previews with the same intended target. Its directional
coverage shows when one proposal follows only part of another. Check paths
against the image even when they agree. Nearby seeds can repeat the same wrong
turn. Retain divergent proposals for review when they may follow different
arms of the target neuron.

### Independent reconstructions and soma exits

Give each worker a full, editable SWC copy for multi-step trials. Let it choose
seeds, tracing order and edits independently. Keep a separate accepted tree.
Review the geometry, parent and descendants before copying a proposed subtree.
Shared agreement is one source of evidence. Check rare alternatives against
the image before resolving disagreements. Do not rank alternatives by elapsed
time, resource use or seed count.

An explicit soma is optional. Trace inward from thin processes, retain the
large fitted nodes, and review how the pieces meet. Inspect the connected
high-radius region of the chosen component and each edge leaving it.
Keep the multi-node soma and its distinct exits. Set types only where reviewed.
The existing radius rule reproduced the 20 labeled soma nodes and five exits
in the supplied reference. On a synthetic fork it included the entire tree.
Neither result establishes a universal radius threshold.

On the same real stack, six orders of three additional seeds gave two to four
connected soma exits. A fifth exit exposed a difference between growing against
an existing trunk and transferring an independently traced subtree. The offset
of its first outside node fell from 76.2 to 6.1–6.9 XY voxel units. The next
split was still 44.5–55.5 units from the reference. The experiment used known
branch locations, the estimated depth weighting and partial trees. Review soma
boundaries and nearby splits separately, even with the expected exit count.

### Review disputed branches

In the real partial reconstruction, one path crossed from one daughter
to the other and omitted the second route. An image-only worker followed
both daughters through the overlap. At Y 1684 their centers were only 1.4
pixels apart in X but 4.6 planes apart in Z. A separate SWC copy recovered
the fork. It agreed with the reference grouping at seven tolerances from two
to ten XY voxel units. The junction positions differed by ten units. Near
the soma, saturation prevented a reliable choice among split locations.
Keep the plausible alternatives and the original image evidence.

In the 16-bit Gold166 edit, the added curved shaft had a local intensity
peak above the flanking comparison level in 28 of 28 sections. The proposed
attachment passed through weaker signal. A separate post-review copy
connected the other end instead. It kept all 258 nodes and changed one
undirected edge. The new connection had stronger signal under both face and
diagonal connectivity across five search radii. Both annotation versions
take this route and have identical local coordinates. Centerline F1 moved
by less than 0.0005 at two voxels despite the change in attachment. Keep
the frozen agent output separate from this reference-informed trial.

### Check the whole partial tree

A second reviewer received the real stack and the 803-node partial SWC
without a location hint or reference. The reviewer ranked the known switch
first among 17 sites. The original path jumped between ridges near nodes
63–65. At the same XY position the two intensity peaks were three Z planes
apart. The proposed fork kept 802 source positions and continued both arms.

After freezing the ranking and fork, we compared two additional daughter
sketches at nodes 282 and 480 with the image and the human trace. Both
followed distinct paths missing from the partial tree. A separate 902-node
copy combined the three proposals using the reviewed attachment points.
The corresponding three branch groupings agreed with the reference across
seven matching tolerances and three depth weightings. The exact split
locations and radii remain uncertain. Agreement on these groupings says
little about the rest of the neuron.

Use [numerical sections](../python/atlas_agent/README.md#inspect-a-branch-numerically)
to compare adjacent ridges and widths along the entire path. Inspect joins
separately from shaft fits. The two can have very different image support,
especially in saturated regions. Keep estimated depth calibration explicit.

### Keep competing attachments separate

Three further sites in that partial tree were reviewed independently,
using seed trials both with and without the host. The reviewers froze their
branches before comparison. On one daughter, two crossing fibers were
separable in depth and the resulting fork agreed with the human grouping.
At another site, the higher of two northern arms was traced back to a
western branch. The annotation instead connects both northern arms. The
cores blend near the proposed joint and the image supports both paths.

Reattaching the higher arm on a separate, reference-informed copy changed
whole-tree centerline F1 by less than 0.0005 at five XY units with estimated
depth weighting. The two choices changed which distal branches share a
stem. Record this uncertainty even if the centerline scores look equivalent.
Use [a batch edit](../python/atlas_agent/README.md#attach-points-from-several-reviewed-traces)
on each working copy to keep the alternatives independently reviewable.

### Review ambiguous connections against the image

Four more daughter proposals were fixed before reference comparison.
[The review page](../python/atlas_agent/README.md#review-alternative-connections)
preserved three independent choices for inspection. One changed the attachment
of a long arm. Two included short projections with uncertain connections.
The main paths stayed the same outside each reviewed region.

At the disputed attachment, the stronger route stayed connected through a
six-pixel corridor up to intensity 142, compared with 87 on the lateral route
after identical smoothing. At five XY units with estimated depth weighting,
the two trees differed by less than 0.001 in centerline F1 but by one shared
branch grouping. At a tolerance of ten even that difference disappeared.
Inspect individual joins across tolerances and keep weak alternatives separate.

### Radius and tracing scale

The human annotation used a 2×2×1 image and rescaled radii. On the same four
arms, tracing the stored half-resolution level with the current fitter brought
all four median radii closer to the annotation. The difference was much smaller
on the thick trunk. Keep native XY units and record the tracing scale. Avoid
a global correction based on agreement with a single annotation.

On synthetic shafts of radius 8–20 XY voxels, an
[image-derived seed radius](../python/atlas_agent/README.md#try-a-radius-from-the-image)
raised the number of native trials covering at least 95% of the centerline
from 2 to 24 out of 24. Two of four radius-24 trials still stopped early.
On the real arms a hint sometimes shortened a trace. Retain both candidates
and inspect continuity, branch assignment and radius separately.

[Independent fitting scales](../python/atlas_agent/README.md#compare-fitting-scales-and-inspect-weak-links)
let agents try a wider model on the original voxels. Keep the default trial.
Wide fits reached farther on some arms and crossed gaps more often on
disconnected synthetic shafts. Check signal between nodes, especially at
bends, tips and possible switches to another fiber. Record the image origin
with each trial. Prefer the full source for final comparisons.

### Crop sensitivity

A saturated patch can acquire a tiny contrast from interpolation roundoff.
The fitter now gives such patches zero correlation. Small changes in a
genuine correlation can still send optimization along different paths.
For independent trials, compare the default with `seed_relative=True`.
Translate the seed exactly and keep the same voxel neighborhoods available.

Across 34 sites, two starting radii and four scales on the real volume,
moving the same data by an integer offset changed working-path coverage
by over ten percentage points in 26 of 272 pairs. The correlation fix
reduced that to 24. The seed-relative trials had identical coverage in
all 272 pairs. On the full image, 154 default trials and 155 seed-relative
trials covered at least 95% of the working path. Either trial reached
that threshold in 165 cases. These figures measure candidate availability.
Check branch membership and connections independently.

On 12 Gold166 development images, translated blocks with ample padding
reproduced all 216 seed-relative trials, including the fitted radii and
growth stop reasons. With less padding only 198 matched. These controls
used six image-derived seeds per block and three scales. They test numerical
repeatability. Use the full source to resolve differences near a crop edge.

### Inspecting weak connections

[Compare nearby routes](../python/atlas_agent/README.md#check-whether-a-weak-join-follows-a-bend)
with the straight join. Each route scores as its weakest intensity, including
both endpoint links. The best route is a lower bound on what a continuous
path could achieve. A six-connected voxel search can miss oblique subvoxel
routes. Neither a low score nor a bright detour establishes branch identity.

In the real volume two overlapping arms stayed bright along their own
paths and had a much weaker connection across depth. At a different fork
two competing attachments reached equal scores by sharing the same final
voxels. Review the route and the branch-specific intermediate points.
Keep ambiguous joins separate from the accepted tree.

[Compare the paths](../python/atlas_agent/README.md#compare-independent-paths)
between the landmarks as well as the endpoints. In a follow-up on the real
volume, 36 seed locations produced 576 trials at each of three Z spacings.
At the estimated spacing, 24 paths approached both ends of a short bend and
all followed its landmarks in order within three XY units. Of 28 paths near
both ends of an earlier fork, ten followed its landmarks. Each group of
landmark matches came from only five seed locations. Changing the depth
weighting reversed the ranking by count. Keep both alternatives for review.

### Tracing through reviewed landmarks

Use [pinned extensions](../python/atlas_agent/README.md#live-tracing-from-python)
when the target depth is known. The native point-to-point search is local
even on a full image. On a synthetic fork, the two tips were close enough
that the search between them excluded the junction. Tracing to the junction
first recovered both arms. Both smart modes also returned paths on all 34
disconnected control requests. Review the intervening signal before joining.

In a second experiment with overlapping daughters, pinning points one third
and two thirds along the straight line from the junction to a tip reduced
wrong-arm excursions from 10 to 5 in 24 straight trials. On curved daughters
they increased from 21 to 30 in 48 trials. Both comparisons used the same
reviewed junction and endpoints. Keep competing routes when
branch identity is unclear.

### Comparing independent seed traces

On 36 synthetic forks with daughters overlapping in XY, seeds from
[transverse peaks](../python/atlas_agent/README.md#find-competing-peaks-in-a-section)
gave both branches a separate trial. Restrict candidates to those passing
the trunk, fork and intended tip in order within three XY units. Choosing
the highest initial fit correlation entered the neighboring arm on 21 images.
Choosing the least overlap with an independent fit of the neighbor beyond the
fork reduced that to nine. On 36 more images with crossings, closer branches
or a third fiber, three lacked an eligible target path. The counts on the
remaining 33 were 16 and three. These exploratory comparisons assume a known
fork and two separate daughters. Keep the shared trunk and review possible
detours before using separation to choose a path.

### Gold166 local tracing pilot

Select one visible process per development image from the signal alone.
The first pilot used the two ends, an estimated radius and transverse
sections along a pinned fit to place independent seeds. Among candidates
reaching both ends, choose the one closest to the median path at equal
fractions of arclength. Freeze all choices before looking at the separately
recorded interior landmarks or reference SWCs.

On the 12 images, all 59 interior landmarks projected in order within three
XY units of the selected paths. Direct pinned fits reached 55 in the forward
direction and 56 in reverse. Against 22 eligible reference versions in the
original voxel coordinates, seven comparisons admitted an ordered match
over the entire local path within two voxels and 18 within four. In two
cases, every point of the prediction was near a reference edge within two
voxels but the nearest endpoint projections were in different components.
Reference provenance and registration remain uncertain.

### Finding a fork from one start

An image-only pilot used three selected development regions. Each prompt
gave a start, a rough direction, a shaft radius and the spacing ratio.
Look for [bright exits around the start](../python/atlas_agent/README.md#look-for-branches-around-a-point)
and grow independent full-image seed traces from the apparent outlets.
Review them in depth before choosing the trunk, daughters and junction.
Freeze the local trees and any alternatives before opening withheld image
landmarks or reference SWCs.

The three trees agreed with the withheld topology of two forks and one
projected overlap. On one fork, all 18 trials near the start followed the
same daughter. Another 24 trials from four locations on the other arm
reached the trunk through that arm. Across all three regions 281 of 282
trials returned paths. One trial was rejected. Selecting the outlets and
placing the joins still involved agent review.

The single-root references connected all five local routes. Two multi-root
versions had distinct endpoint IDs at identical junction coordinates.
Keep these graphs separate when evaluating connectivity. The narrow and
broad junctions differed from the withheld image marks by 0.75 and 3.13 XY
units and from the corresponding SWCs by 2.68 and 9.13. Distances account
for Z spacing. The broad junction remains uncertain. These selected regions
give no estimate of whole-neuron recall.

Check radius separately from connectivity. Among 42 pairs reaching the
same outlet with the same seed and initial radius setting, scale 2 gave a
larger median shaft radius than scale 1 in 40 pairs. These trials reuse
the same images and are correlated. No scale 1 trial met the local
endpoint criteria on the dimmer arm of the broad fork. Compare radius
estimates at native resolution along the reviewed route before deciding
how to combine scales.

### Radius evidence on fixed paths

A fixed-axis native score sweep confirmed that fitting scale changes the
sampled surround and the relative weights of the bright core. Even on the
same continuous radial signal a larger scale can favor a larger or a
smaller radius. Keep scale as a way to explore paths. Avoid a global
correction factor.

On 56 separate synthetic volumes with known paths, the median of per-volume
median absolute percentage errors was 4.3% for the existing seed-radius
hint, 6.5% for the [lateral half-width](../python/atlas_agent/README.md#inspect-widths-on-a-fixed-path)
and 6.5% for the median across 16 diameters. This used the 834 of 840
positions measurable by all three. Errors were much larger on poorly
resolved thin shafts. On the real 0515 spans the out-of-plane width often
exceeded the lateral width. Retain directional evidence for review. No
automatic change to stored radii follows from these tests.

On those 56 volumes an RPC bounds check discarded 73 of 336 native
paths because a terminal center lay beyond the image. After removing
the check, all 336 dense results matched the native coordinates and radii.
All 73 recovered branches also matched after commit and readback.
Paths covering the central evaluation sites rose from 219 to 285. This
measures the availability of candidate paths. Their connectivity still
needs independent review.

### Successive junctions and shared review

In a selected 0515 region two image reviewers followed one start through
two successive forks. The side branches overlapped in XY but were nine
Z planes apart. Of 126 trials on the native shaft, three followed the
higher branch to the evaluation plane and 38 followed the lower one.
Only explicit starting radii recovered the full higher branch here.
The trials reused seeds and include failures.

We froze the assembled tree, another attachment and a possible short tip
before opening the human SWC. The reference had the same two forks and
three continuing paths as the preferred tree. Fork positions differed
by 5.52 and 2.43 XY voxel units after accounting for Z spacing. The other
first attachment was closer to the reference junction but agreed less
well along the arm. The short tip remains uncertain.

Keep coordination in the reviewing client. A human or agent can inspect
the same image, work on a separate SWC and offer a branch with its source,
base revision, supporting evidence and unresolved alternatives. Recheck
the destination and attachment after each edit. Node indices belong to a
particular revision. In this trial copying the branches in either order
preserved both geometry and connectivity. Stale copies were rejected.
Keep fitting and edits in Atlas and transport in Scene RPC.

### Following all three open paths

Three reviewers continued the 0515 tree from Y3250 to Y3650. Importing
their reviewed branches in all six orders produced the same 488-node
tree. The frozen extension and the human SWC agreed on all six new forks
and all eight paths reaching the evaluation plane. The remaining arm
faded near the stack surface. The preferred trace stopped 25.25 scaled
XY units from the human endpoint. A speculative extension reduced that
distance to 11.09 but crossed weak signal. Keep the ending open for review.

For 49 seed locations at three initial radius settings, 54 of 147
seed-relative fits at scale 1 contained the reviewed path, compared with
106 at scale 1.5 and 107 at scale 2. Trying all three recovered 119.
The [ordered coverage check](../python/atlas_agent/README.md#check-a-candidate-against-a-reviewed-route)
used a six-unit tolerance on the branch beyond the uncertain join.
Matches allow either direction and unused ends. Inspect attachment,
off-route growth and radius separately. The short final daughter
needed additional seeds outside this comparison.

### Finding exits and locating the fork

On two previously unused Gold166 stacks, reviewers chose shafts and
marked exits from the images before opening the SWCs. A fixed minimum
reach found seeds near 7 of 8 fruit-fly guides and 3 of 12 zebrafish
guides. Paths can turn or run along the shaft. Distance from the shaft
understates how far such paths travel.

In follow-up trials, [sampling bands along the shaft](../python/atlas_agent/README.md#look-for-exits-along-a-reviewed-path)
found more seeds, including repeated hits. Some guides shared a stem or
crossed onto a different fiber. Check the trial against the image and
score the first segment of each direct child separately. The zebrafish
distances here are in voxels because calibration was unreliable.

On 0515, further seed trials covered all six reviewed daughter paths
beyond the join. Only three had a trial covering the junction as well.
On one arm, all 16 trials following the fork also ran along the parent.
The globally closest fitted node projected far from the fork in every
case. The near end of a shared stretch helped locate the region but
remained too variable to choose the attachment automatically.

### Following a trial from its seed

On two further Gold166 stacks, image reviewers supplied local parent
paths and distal daughter guides. We froze the estimates before opening
the SWCs. [Walking outward from the seed](../python/atlas_agent/README.md#locate-a-possible-fork-from-a-seed)
located 12 of 13 reviewed forks within six units, compared with five by
closest node. Against the human fork nodes the counts were nine and
four. The experiment included a closest-approach estimate for gaps and
counted one failed guide as a miss. The original SWCs sometimes split
before the two arms separate visibly. A later targeted sweep recovered
the failed route.

The parent was supplied in this test. On a confirmed crossing, extended
native fits reached a common fork upstream. Contact elsewhere on the
same two paths cannot justify a local join.

### Choosing among nearby parents

On two further Gold166 stacks, the original SWCs supplied distal guides
and competing paths. With the connections hidden, an agent inspecting
the image matched the reference parent at all 16 sites. Another agent
with access to native fits matched 15. When reviewers saw a single
candidate, they accepted all 16 reference paths and two of 16 alternatives.
These sites share anatomy and the guides came from the references. This
tests local choices, not discovery of an entire tree.

Repeated fits can agree on the wrong fiber. A vote across seeds made
three proposals on the real sites, all matching the reference, and left
13 open. With the reference removed it made one false join. It also
passed a synthetic test where only the connection changed between two
parents and a free end, yet failed on nearby parallel fibers. Inspect
which strand each fit follows at the seed and along the approach. A
dark stretch warrants review even when the final contact is bright.

### Whole-cell tracing from a starting segment

Two reviewers followed a shaft in Gold166 Image10 without reference
guides. We combined their image evidence with independent native fits
and froze five trees before opening the two identical reference files.
At a tolerance of four lateral voxels, the preferred tree covered 97.6%
of the reference length. Only one of five reference tips matched within
six units. The reconstructions differed in terminal extent, short side
branches and branching near the cell body.

The most consequential choice was a crossing. The preferred tree and
an alternative attaching the northbound arm to the brighter shaft had
nearly identical whole-tree F1 scores. For the path from the soma to
the deep tail, reference coverage fell from 97.1% to 37.6% with the
alternative. Inspect both approaches in depth and follow each proposed
connection to a distant landmark before choosing a turn.

### Dense arbors and short terminal branches

On the Gold166 fruit fly Class III membrane + MT stack (1024 × 1024 × 29),
two independent readers started from one shaft among several neurons.
We froze six trees and twelve landmarks before inspecting either
annotation. Both references share much of their geometry. Treat them
as related versions. Eleven landmarks had a node within six lateral
voxels in each tree. The preferred reconstruction agreed with both
references on all nine distinct nontrivial groups of those landmarks
downstream of a common ancestor. This only checks the sampled branches.

Changing the southern connection slightly improved whole-tree F1 against
the original annotation (86.56% to 86.59%) while dropping the southern
path F1 from 94.04% to 51.21%. Moving a smaller eastern branch preserved
all nine groups but reduced its path F1 from 87.2% to 67.0%. Check both
the grouping and the route. Use repeated `--route` pairs in
`util/benchmark/score_tracing.py` with corresponding SWC node IDs and
verify that both roots represent the same soma.

Short processes remain a major source of disagreement. Only 91 of 149
reference tips matched the 206 predicted tips within six lateral voxels.
Image review found omissions on both sides and false twigs at crossings.
An exploratory comparison of the two blind trees flagged 16 of their
457 terminal paths with at least four units of length farther than
four units from the other tree. These included all five sites edited
after review. We chose this check after seeing the discrepancies.

### When two trees cover the same signal

On an unseen Gold166 fruit fly Class I membrane + F-actin stack, we
fixed the same test before tracing. It flagged **none of 76 terminal
paths**. We reviewed 24 masked controls covering 22 distinct tip pairs.
The flag-only tree stayed identical to the baseline. Comparing the
blind trees gave 100% whole-tree F1 at four lateral voxel units, yet
two of 37 matched tips followed different paths back to the soma
(81.6% and 89.9% path F1). The two unmatched tips lay near other shafts.

We kept both parent choices at each contact before opening the two
annotations. They disagree on the western route. Both favor continuing
the eastern arm through the overlap. Even the annotations share a tip
at the same XYZ with only 67.1% path F1. One version takes a long
detour through a nearby bundle. The image supports a shorter route.

Review missing stretches, unmatched tips and competing root paths
separately. Retain alternative attachments when the image cannot
resolve a contact. The automatic route check was exploratory here.
Comparing two trees alone misses a wrong turn they both make.

### Reviewing a single tree against the source image

On the Class III stack, both initial trees took similar shortcuts near
the hook at (185, 901, 24) and the short arm at (747, 695, 10). A
[whole-tree signal check](../python/atlas_agent/README.md#review-weak-connections-across-a-tree)
found both. A third site looked like one meandering branch in the
reviewed tree. One raw plane showed three distinct ridges, and
independent seed trials supported each of the three shorter paths.

In this retrospective test we grouped weak edges through nodes below
64/255. We examined groups with two bright anchors, a minimum below a
third of that threshold and no route reaching half the threshold within
2.5 lateral units of the direct link. Seven groups met those conditions
before image review and one afterward. The counts varied with threshold.
The edited tree still shared all nine landmark groups with both
annotations. Whole-tree F1 rose slightly against one and fell against
the other. These criteria prioritize review and cannot validate a repair.

Check nearby free ends separately. The Class I detour left two tips
one unit apart on a bright ridge with 107 units of intervening cable.
Joining them directly would create a cycle. Inspect the existing route
and alternative parents first.

### Checking branches whose tips end in different places

On Gold166 Image7 we combined those checks before seeing the annotations.
The two independent trees agreed on all 23 paired tip routes. Five
terminal branches needed review. Extending three tips along faint
signal reduced agreement with both annotations. Keep the
shorter endings available when the identity of a distal bead is uncertain.

Exchanging parents at each of three crossings preserved 100% whole-tree
F1 against the original tree at four lateral units. Against the later
annotation, matching tips missed one exchange. Comparing paths to the
soma from inside shared stretches caught all three. This exploratory
check also paired neighboring parallel branches in a Class I control.
Requiring each anchor to be closest to the proposed shaft in the other
tree removed both false alarms. Test this rule on new images before
using it to prioritize review.

### Complementary route checks on Gold166 Image5

Two independent traces scored 99.29% whole-tree F1 at four lateral
units. Paths to two tips just 1.78 units apart followed different arms
to a short hook (56.64% path F1). Its 7.4-unit branch fell below the
eight-unit minimum for interior matching. Conversely, all 13 matched
tip paths agreed between two related annotations when compared from
the same shaft. Two of 26 interior paths flagged a disagreement at
the same western crossing. Keep both tests and review unmatched ends.

Changing only the file root of one annotation raised 13 interior and
five tip alerts below 95% against itself. In a follow-up check, starting
from corresponding shaft nodes removed all 18 alerts and still exposed
three deliberate parent exchanges. Verify the starting points before
attributing low path scores to a tracing error.

### Whole-neuron study on slice15

Reconstruct the selected neuron throughout `0515_3to33.nim`. Give each
reviewer the full volume, the same target soma or confirmed starting
shaft and a separate SWC. Follow the shaft in both directions and check
every soma exit. Use local views and seed fits for detail. A review
window never defines a branch endpoint.

At a crossing, follow competing paths in both directions. Check how
each fits the evolving tree and whether a neighboring neuron explains
the continuation better. Revisit earlier assignments as the tree grows.
Record unresolved alternatives, weak endings and branches cut by the
acquisition boundary separately.

Freeze the whole reconstruction before comparing it with the human SWC.
Report missed branches and incorrect attachments across the full tree.
Earlier studies used parts of this reference, so treat slice15 as a
development case when assessing human-level performance.

The first whole-volume reconstruction selected before comparison reached
95.46% centerline F1 at five lateral voxel units. An independent trace
reached 96.83%. Both scores include paths whose attachment is uncertain.
Reassigning three contacts in the selected tree kept 99.90% centerline
F1 between versions. Yet only 37 of 52 reference groups of downstream
landmarks matched, down from 47. This exploratory comparison used 59
shared image landmarks outside the soma. Check unmatched branches
separately because the shared landmarks cannot detect missing paths.

Three fresh reviewers received the whole image, target soma and disputed
locations without prior trees or scores. They favored extending one
low-Z branch and stopping another before a shallow crossing. The second
decision lowered agreement with the human trace. The competing strand
turned more smoothly through the contact, and native seed fits followed
it from both sides. Its cell of origin remains unknown. Keep both trees
for review.

At a southern crossing, native fits repeatedly followed the brighter
strand. None traversed the full set of landmarks on the thinner target
path, even though multiple image reviewers could follow it on both
sides. A successful fit supports the existence of a path. Review its
identity in the whole tree and record which alternatives were tried.

### Whole-neuron study on Gold166

On a Gold166 development stack new to this study, two agents built whole
trees from the image and a shared soma marker. A third mapped paths
independently. We froze the trees and review decisions before comparing
branches with the annotations. The reviewed tree reached 87.02% centerline
F1 within 0.4 µm, essentially tied with the stronger independent tree.
At 1 µm only 27 of 65 reference tips matched. Five matched pairs had
less than 70% route F1 from the soma. In an exploratory check, two agreed
fully outside a 12 µm neighborhood of the soma. Three still followed
different routes through the arbor.

Check which end of a strand connects to the tree, even when both tracers
agree on its shape. Reversing one proposed attachment preserved 99.98%
centerline F1 between versions at 0.4 µm. All 58 matched tip routes still
agreed at 1 µm because the disputed tip itself was unmatched. Inspect
unmatched tips from both trees and compare paths from shared interior
points. Keep these checks separate from decisions about the soma.

## Blind synthetic trial and full-volume review

A fresh agent received the packaged tracing skill, a synthetic stack,
the soma location and approximate radius, and voxel spacing. The expected
arbor and scoring code stayed outside the workspace until the SWC and
snapshot were frozen. The agent inspected projections and raw signal,
tried native seed fits and retained both the partial and complete native
alternatives. It used custom Python for component analysis, profile fitting
and guided placement on the regular shafts.

The export matched the saved project byte for byte. Its trunk, fork and
two tips had the intended connectivity and positions. Each traced path
projected monotonically along its intended segment and the largest deviation
was below 1e-12 voxel. Shaft radii matched the synthetic half-height widths.
A brighter fiber crossing in projection stayed separate. Whole-tree review
found a single exit on the partial native tree at the omitted arm. Three
unclipped passes over the final tree found none. This controlled case tests
the workflow. The straight segments and smooth profiles make it unusually
easy to fit. Independent API-host and human comparisons remain open.

On the existing Gold166 091202c2 development reconstruction, the same review
covered all 10,051 nodes and 59 tips. A band from 0.3 to 0.6 µm beyond the
traced surface returned 2,264 connected patches at raw signal 40 and 281 at
100. Patches include signal from neighboring structures and thick shafts.
Fourteen terminal profiles left the source on at least one outward sample
through 2.4 µm. One inward profile reached a junction before the full
distance. Keep those missing samples distinct from measured background.
These runs evaluated image support for an existing trace. They did not
reconstruct this cell anew.

## Withheld branches in a complete arbor

For a positive control on 091202c2, select terminal paths from the Reviewed
reconstruction using geometry alone. Require at least 20 µm of cable,
8 µm clearance from the image faces and 24 µm from the soma center. At
the fork require two remaining segments at least 8 µm long, diverging by
at least 140° using the nodes nearest 3 µm along each segment. Six paths
qualified. Take the two most isolated and two most crowded using minimum
node separation from nonincident paths over the first 6 µm. Withhold all
four together, keeping their forks. The remaining tree has 9,638 nodes.

Search the entire volume with the [candidate workflow](../.agents/skills/atlas-tracing/references/live.md#compare-possible-branches-at-several-signal-levels).
Require face-connected signal from the tree, across an offset of 0.3 µm,
to a band 1.5–2.1 µm beyond the modeled surface. Group connections using
shared faces throughout. This differs from the earlier exit study, which
also grouped diagonally adjacent hits for display.

| Raw level | Groups reaching band, intact | Groups reaching band, withheld | Distal peaks, withheld | Withheld arms with nearby peak |
|---:|---:|---:|---:|---:|
| 100 | 1 | 1 | 14 | 0 |
| 40 | 7 | 8 | 83 | 1 |
| 20 | 14 | 18 | 392 | 3 |
| 15 | 37 | 41 | 741 | 4 |
| 10 | 104 | 99 | 2,003 | 3 |

Count a peak within 0.5 µm of the first 6 µm of the omitted centerline.
No intact scan placed a peak there. Levels 15 and 10 were follow-ups after
level 20 missed one arm. Lowering the threshold can merge patches, changing
which voxel is brightest. At level 15 one connected region supplied 655
peaks. Visiting one patch per group first distributed the initial trials
across all 41 groups. The remaining peaks were retained and tested.

Grow a native independent fit at every level-15 peak for each scale with
seed-relative coordinates, calibrated depth and dense output. Sample each
omitted path every 0.1 µm, including its tip. For each fit measure the
longest consecutive stretch of samples within 0.5 µm of its polyline.
The table shows the best span in µm **after** comparison with the omitted
geometry. It measures available alternatives. Selection by an agent
without the hidden paths remains an open test.

| Path index | Omitted length | Scale 1 | Scale 1.5 | Scale 2 |
|---:|---:|---:|---:|---:|
| 53 | 46.7 | 2.2 | 3.7 | 4.0 |
| 74 | 41.0 | 10.9 | 37.2 | 25.5 |
| 17 | 52.2 | 8.4 | 8.5 | 8.7 |
| 88 | 22.7 | 18.2 | 11.4 | 5.9 |

At a farther 3.0–3.6 µm band the same level gave 193 peaks. Scale 1
missed path 53 and changed the other best spans by at most 0.1 µm.
Longer native traces can continue onto a different shaft. Even a 130.4 µm
fit overlapped path 53 continuously for only 4.0 µm. Check local image
support and where a path connects before accepting an edit. These are
development controls on a previous reconstruction. Neither biological
ownership nor human performance can be inferred from this comparison.

## Portable framework checks

These are development regressions on familiar data. Run the distributed
skill outside the checkout. Use the [command workflow](../.agents/skills/atlas-tracing/references/live.md#trace-and-review-through-the-commands).
Keep the archived projects unchanged. Neither comparison requires input
landmarks, disputed node IDs or a human annotation.

- **Gold166** — Compare Reviewed and Alternative with tolerance 1 µm,
  pitch 0.5 µm and maximum angle 40 degrees. All 58 unique tip pairs
  have complete route agreement. One tip per tree lacks a unique match.
  Of 10 reversed stretches, two are mutually closest at the interior
  anchors. Both point to the same reversed attachment on paths 70 and
  82. Rootward route F1 there is about 0.264. A fresh agent found the
  competing junctions from the package alone. The summary now groups
  these stretches and includes both endpoint pairs.
- **slice15** — Import D and E through Atlas. At provisional spacing
  (1, 1, 5.0472259346), tolerance 10, pitch 5 and maximum angle 40 degrees,
  three of 61 mutually paired tips have route F1 below 0.95. The values
  0.372, 0.609 and 0.933 identify the previously changed connections.
  The reporting threshold is specific to this check.
- **Synthetic fork** — Starting at the soma, run candidate discovery,
  compare native scales, accept a guided stem, attach a reviewed interval
  in reverse order and accept a hosted fit for the other arm. Inspect the
  whole result against the image. The first right tip stopped early. A
  guided extension removed the remaining signal exit at raw level 80,
  offset 2 and width 5. The exported tree had one root, one fork and two
  tips on the target plane. The brighter crossing in a different plane
  stayed separate. This checks the editing workflow on a known fixture.

## Whole-neuron trial with the portable skill

**Protocol.** From unused Gold166 development volumes with a direct
spacing file, take the smallest complete stack. The mouse retinal image
`140918c8` has 800 × 800 × 31 voxels. Use the sidecar calibration of
0.35 × 0.35 × 1 µm and keep the original XYZ coordinates. The evaluator
identified the target from the image at (371, 483, 22), radius 19 lateral
voxels. A fresh tracer received that landmark, the image and the extracted
skill. A second reader examined the source independently. The reserved
evaluation set was untouched.

The tracer called the portable CLI and Python API, using short Python
helpers to batch calls, print results and check repeated fits. The agent
chose seeds, parents, intervals and guides. Native Atlas generated the
paths and radii. The skill was updated during the run. This checks an
assisted development workflow. A fixed-version replication is still needed.

### What the image review changed

- At (296, 405), a two-voxel search found maxima at z12 and z17 even
  after moving the click by one voxel on each axis. The two processes
  stayed separate.
- An outdated parent index put a junction too early. Forking from the
  previous checkpoint and repeating the independent fit preserved all
  41 chain samples. Changing the parent shortened the bridge from 7.89
  to 1.85 µm and raised its minimum raw signal from 9.63 to 130.69.
  Repeating the repair on a copy gave the same SWC bytes.
- After a whole-tree scan the tracer continued a shaft to the stack
  boundary near (521, 167) and adjusted two tips. The first frozen
  reconstruction had 35 tips. The second reader identified another
  faint line near (468, 382, 13). Comparing three guides and six seed
  trials led to a five-edge addition. All earlier edges stayed intact.
  The reviewed tree had one component, 1,132 nodes, 30 forks including
  the soma, 36 tips and 2,174.95 µm of centerline.

### Comparison after freezing both trees

The sorted annotation has one component and 39 tips. The stamped file
contains 80 components. They share 881 exact XYZ positions and score
98.50% against one another at two voxels. Treat them as related. Compare
each separately using the [pair protocol](#scoring-a-pair).

| Tolerance | Sorted precision | Sorted recall | Sorted F1 | Unique tip pairs with sorted | Stamped F1 |
|---|---:|---:|---:|---:|---:|
| 2 voxels, primary | 87.60% | 89.25% | 88.42% | 10 | 90.08% |
| 1 voxel | 54.68% | 56.18% | 55.42% | 3 | 57.34% |
| 4 voxels | 97.73% | 98.66% | 98.19% | 23 | 98.44% |
| 0.7 µm | 72.19% | 71.65% | 71.92% | 9 | 73.22% |
| 1.4 µm | 94.77% | 94.26% | 94.52% | 13 | 95.35% |

The first tree scored 88.26% against the sorted annotation at two voxels.
The added branch improved coverage slightly. Its parent is close to the
annotation's fork, though the exact endpoint differs. Among the ten paired
tips, five splits agreed and one appeared only in the annotation.
Shared stretches covered 64 of 72 sampled annotation branches and 61 of
65 proposed branches. Their connectivity yielded 20 shared partitions,
11 only in the annotation and nine only in the proposal. These partitions
are conditional on the matched stretches. Several can change together
when one attachment moves.

At (660, 411), peaks near z14 and z19 and a dim interval leave the
eastern tip's parent uncertain. Near (429, 352) a short reversed match
involves a crossing. Two tracks approach there in both trees. Check the
neighboring slices and both routes before treating a reversed match as
a wiring error. Near (537, 607) the annotation connects the z20 and z30
peaks, while the proposal ends near z20. A longer proposed extension
at z30 elsewhere follows the last visible plane. The biological endpoints
remain unknown.

The exercise took about 19 minutes including tool updates. There was no
blinded human correction pass, separate model billing measurement or
independent radius standard. This single case cannot establish human parity.

### Native capture checks on the frozen trees

The [packaged workflow](../.agents/skills/atlas-tracing/references/live.md#inspect-in-3d)
captured the full arbor from two directions and the two contacts above
from three directions each. All 24 embedded 3D PNGs matched separate
Atlas captures of the source, reviewed SWC and sorted annotation. Four
depth checks at Z14, Z19, Z16 and Z20 reproduced all 36 orthogonal PNGs.
The saved projects were unchanged. These comparisons verify capture
consistency. The eastern attachment remains open.

A two-channel test placed one bright voxel on the target and a different
voxel in the other channel. At high magnification the projected soma
silhouette stayed centered in front, side and oblique views. The oblique
intensity maximum was 1.5 output pixels from center at the default ray
sampling rate and 0.5 at rate 16. Verify a seed in voxel space before
using it. A rendered maximum depends on the viewing angle and ray steps.

## Guiding a path through a crossing

The portable skill used the live scene client on the synthetic fork. The
center pixel of a view aimed at XY (68, 140) returned both the target at
Z14 (215) and a brighter fiber at Z33 (255). After varying the camera,
sampling rate, channel range, slices and SWC style, restoring the settings
reproduced the original screenshot byte for byte.

The direct fit from (120, 20, 14) to (20, 140, 14) rounded the corner.
Pinning (120, 140, 14) and (68, 140, 14) preserved both positions and stayed
on Z14. The rejected trial left the tree untouched. Accepting the guided
trial reproduced all 21 preview points including the parent and their radii.

On a private copy of the Slice15 working tree, withholding 79 distal nodes
left 12,990 nodes in the full volume. Three trials extended the same parent
near (1136, 4151, 35) to (1208, 4268, 44). Four previously marked shaft
positions were withheld from every fit. The NIM reports unit spacing.
Fitting and point-to-polyline distances below use the earlier review's
provisional Z weight of 5.0472 relative to XY.

| Intermediate pins | New nodes | Mean distance | Largest distance |
| ---: | ---: | ---: | ---: |
| 0 | 17 | 2.26 | 4.57 |
| 2 | 16 | 1.88 | 3.46 |
| 5 | 18 | 1.43 | 2.91 |

Remeasuring the same paths with unit spacing gave a smaller mean distance
with five pins than with the direct fit (0.90 versus 1.37 voxels), but a
larger maximum (2.17 versus 1.59). The checkpoints and pins came from the
same earlier image review. These distances measure local agreement. They
cannot settle ownership where the
two shafts merge in the image. All three trials remain deferred.
