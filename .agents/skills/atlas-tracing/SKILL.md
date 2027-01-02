---
name: atlas-tracing
description: Trace a target neuron in a microscopy volume using a local Atlas desktop app, resume an Atlas tracing project, inspect SWC topology and seed alternatives, or export a reviewed reconstruction. Use for neuron reconstruction and review in Atlas.
---

# Atlas neuron tracing

Identify the target neuron and requested output. For an existing project use
the folder containing `tracing.sqlite3`. For a new one, establish the image,
target soma or confirmed shaft, and calibration. Ask for a distinguishing
landmark when several neurons are plausible. Keep image data, project files
and exports local unless the user requests sharing.

## Saved project

Run the bundled script relative to this skill with Python 3.12 or later.
If the default interpreter is older, `uv python find --offline '>=3.12'`
can locate a suitable installed interpreter. Basic inspection, review decisions and export
work offline with just the Python standard library. Read the JSON
yourself and give the user a concise assessment in their own terms.

```sh
python3 scripts/atlas_trace.py status PROJECT
python3 scripts/atlas_trace.py inspect PROJECT --branch NAME --summary
python3 scripts/atlas_trace.py inspect PROJECT --branch NAME
python3 scripts/atlas_trace.py trials PROJECT --branch NAME
python3 scripts/atlas_trace.py trials PROJECT --branch NAME --id ID
```

Check the working copy and snapshot before interpreting indices. A branch
name selects a complete SWC. A path in that SWC runs between a root, fork
or tip. Coordinates are zero-based XYZ voxels and radii are lateral voxels.
Lengths use the saved voxel spacing. Do not assign a physical unit without
evidence of calibration. A fork count includes roots with multiple children.
Identical counts do not establish matching connectivity or completeness.

When an independent reconstruction is requested, fork the intended saved
state. Export only to a new file. Pin the snapshot you inspected.

```sh
python3 scripts/atlas_trace.py fork PROJECT NEW_NAME --branch NAME --expect-snapshot ID
python3 scripts/atlas_trace.py fork PROJECT REPAIR --branch NAME --from-snapshot EARLIER_ID --expect-snapshot ID
python3 scripts/atlas_trace.py export PROJECT OUTPUT.swc --branch NAME --expect-snapshot ID
```

To recover from a mistaken edit, choose an earlier checkpoint in the
branch history from `status`. Fork there and recheck the parent indices
on the new branch. Keep the original tree and its trials for comparison.

## Native visual review

Start with the complete neuron in Atlas. Choose the view that best tests
your hypothesis. Change direction before deciding whether two fibers meet.

- For exploration use the bundled [live SceneClient](references/live.md#explore-the-live-scene).
  You can load data before creating a project, discover all controls exposed
  by each object, vary the camera, contrast, cuts, oblique slices and SWC
  appearance, then pick candidate depths from a captured frame. Live changes
  affect the desktop. Coordinate with anyone sharing the view.
- For repeatable [private captures](references/live.md#inspect-in-3d) use
  `render` for matched source and SWC views. Its presets are optional.
  Use `views` for orthogonal projections and `depth` for numerical evidence.

```sh
python3 scripts/atlas_trace.py render PROJECT VIEWS --branch NAME --expect-snapshot ID
python3 scripts/atlas_trace.py report PROJECT REVIEW.html --branch NAME --expect-snapshot ID --reason "Evidence" --alternative OTHER "Remaining uncertainty"
```

Both commands need the source file and an installed Atlas. They open a
private renderer. The optional HTML report embeds actual image captures.
Keep it private. For a geometry-only handoff use `inspect` and `export`.

## Compare trees and trials offline

Use Python with NumPy and SciPy, or replace `python3` with `uv run --script`.
The two trees must be branches of the same project. Trial IDs must belong
to the specified branch at its current snapshot. Record tolerances and
snapshot numbers alongside the evidence.

```sh
python3 scripts/atlas_trace.py compare PROJECT OTHER --branch NAME --expect-snapshot ID --expect-other-snapshot OTHER_ID --step PITCH --tolerance DISTANCE --max-angle DEGREES
python3 scripts/atlas_trace.py compare-trials PROJECT ID1 ID2 --branch NAME --expect-snapshot SNAPSHOT --step PITCH --tolerance DISTANCE --max-angle DEGREES
```

Use calibrated distances and a positive sampling pitch fine enough to
resolve short overlaps. Choose a local angle below 90 degrees. Coarse
sampling can miss a match and neighboring parallel fibers can match.
Use `--summary` for counts and a list of `reversed_path_pairs` with
endpoint coordinates. This groups mutually closest reversed stretches
by path pair. Save full JSON to review all competing matches and the
corresponding entries in `shared` at the listed zero-based indices.

- Check unmatched tips on **both** trees. Tail length ends at the first
  contact with any opposing centerline, possibly a crossing. Only mutually
  unique tips in tolerance enter `tip_pairs`.
- Check `shared` for reversed stretches and route differences even when
  paired tips agree. Each route runs from its component root to a tip or
  shared interior point. `route_f1` measures centerline agreement along
  those routes. Check the longest gaps and root placement. A
  `mutually_closest` pair has no equally close or closer competing path
  at the tested anchors. Several stretches can flag one disagreement.
- In a trial comparison, review supported intervals and `tree_overlaps`.
  Distinct seed positions and repeated fits from one seed are different
  evidence. Arclength starts at the first native chain point, excluding
  any parent bridge. Reversed traversal alone is normal for seed fits.
  Preserve plausible alternatives until checked against the image.

## Live tracing and review

Read [the live workflow](references/live.md) for seed searches, guided
trials, connection checks and applying reviewed edits through Atlas.
Use one editable copy per writer. Inspect the complete arbor against the
full volume to establish ownership. Use `views` to compare the saved tree
and a trial against the source. Check nearby XY points with `depth`
before selecting a seed or joining a crossing. Compare independent native seed fits and guided edits.
A single fit can legitimately traverse a bifurcation. Use the live
`support` command to check possible missing branches and endpoint signal
across a saved tree when the full channel fits in memory. Use `candidates`
to compare connected signal at several thresholds and spread native
seed trials across the arbor.

Prioritize correct connectivity, missing branches and false joins. Review
radii separately. Keep the recommended reconstruction, competing placements
and evidence for unresolved decisions. In a blinded benchmark, freeze the
reconstruction before reading annotations. Report which conclusions have
image support and which were inferred from geometry alone.
