# Neuron tracing in Atlas

**Goal.** Determine whether an agent using Atlas can reconstruct a neuron as accurately as
an independent human tracer and reduce the time a reviewer spends correcting the result.
Prioritize interactive reconstruction of a selected neuron in a volume with multiple
neurons. Use Auto Trace as a separate comparison where its target is well defined.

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
The scorer preserves XYZ and ignores radius. Precision measures the fraction of predicted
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
branch comparisons. Five reference files consist of separate unbranched paths. Treating
identical positions as connected would turn 1,398 components into nine. Keep the original
links and flag these files for review. Coincident endpoints can also belong to different
neurons. Across the collection, 85 of 147 paired targets have a sorting header naming the
other version as a source. No pair has verified independent human authorship.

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

### Next evaluation

Use the same target and time budget on the 12 development stacks. Specify the start
and target **before** each run. Record uncertain joins, missed branches, time spent
choosing views and correcting edits, and whether inspecting a fitted proposal changes
the decision. Keep the references separate until the traces are frozen. Report local
geometry, connectivity and whole-volume coverage separately.

## 4. Test human-level performance

Measure length-weighted centerline precision and recall, missed branches, false joins,
fragmentation and a connectivity score such as [DIADEM](https://diadem.janelia.org/metric.html)
where its registration assumptions hold. Use physical distances only with reliable calibration.
Report per-stack scores, failures, wall time, model cost and blinded reviewer correction time.

On a frozen test set, compare human and agent traces against the same independent references.
Estimate human-to-human variability using verified independent tracings or a blinded repeat
annotation study. Set tolerances and non-inferiority margins before scoring. Report paired
confidence intervals by specimen and results by acquisition group. Require comparable
geometry and topology, including serious false joins. Without an independent human comparison,
report agreement with the available references and leave human parity unclaimed.
