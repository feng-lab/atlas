# Neuron tracing in Atlas

**Goal.** Determine whether an agent using Atlas can reconstruct a neuron as accurately as
an independent human tracer and reduce the time a reviewer spends correcting the result.
Measure the value of the agent against Atlas Auto Trace on the same images.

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

## 2. Establish a blind baseline next

Keep a private evaluator manifest with image identity, spacing, target neuron, annotation
origin and quality flags. Distinguish algorithm output, edits of the same draft and independent
traces. Lock development and held-out groups before tuning. Group related specimens together
and reserve entire acquisition sources where practical. Record all exclusions and failures.

Give the agent a separate workspace with anonymized images, approved metadata and its own
predictions. Withhold ANOs, SWCs, revealing names, reference overlays and per-case scores.
Freeze each prediction before scoring. Report image-only and human-seeded runs separately.
For ambiguous multi-neuron images, define a common target selection rule before running.

Start with a proposed 12 development stacks spanning bit depths, anisotropy, signal quality,
crossings, sparse branches and dense arbors. Save the unedited [Auto Trace](USER_GUIDE.md)
result, parameters, runtime and peak memory. Exercise the [blocked tracer](Atlas_Blocked_Auto_Trace.md)
on large inputs. Unit-test scoring with identical, resampled, shifted, disconnected and
wrongly joined trees, including two trees with the same points and different connectivity.

## 3. Measure what the agent adds

For each pilot stack compare Auto Trace alone, Auto Trace with agent correction and a
seeded agent reconstruction. Give the comparison arms the same target information.
Use existing CLI tracing, [Python region reads](../python/zimg/README.md) and
[Atlas views](SCENE_SERVER.md) first. Keep a log of actions, rejected edits and elapsed time.

1. Inspect the whole volume and the provisional tree. Prioritize unexplained signal,
   abrupt endings, uncertain joins, crossings and detached components.
2. Request a local image with and without the candidate overlay. Inspect XY, XZ and YZ,
   adjacent slices and an oblique view as needed. Return the transform to base voxels.
3. Request a seeded branch or point-to-point path. Let the native tracer fit the centerline
   and radii. Compare alternatives and check for unsupported links or duplicate branches.
4. Accept, reject or flag the proposal for review. Preserve undo and the previous revision.
   Stop at a fixed budget and save an SWC plus the unresolved locations.

**Done when** every pilot case has a result or an explicit failure, and a paired report
shows which corrections helped, which hurt and where time went. Use those failures to
select the smallest useful additions to [the agent tools](AGENTS_GUIDE.md).

## 4. Improve the tools and test human-level performance

Reuse an open image and versioned tree across requests where repeated loading dominates.
Expose local views, neighborhood queries, seed or extend, reversible connect or detach,
and edit previews through the same core as interactive tracing. Report changed nodes and
edges, no-op reasons and stale revisions. Validate edits for cycles and invalid parents.
Require a measurable improvement on development cases before expanding the interface.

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
