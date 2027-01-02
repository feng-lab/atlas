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
can locate a suitable installed interpreter. The saved-project commands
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
python3 scripts/atlas_trace.py report PROJECT MAP.html --branch NAME --expect-snapshot ID
python3 scripts/atlas_trace.py export PROJECT OUTPUT.swc --branch NAME --expect-snapshot ID
```

For visual review, give the user the standalone HTML map. It contains the
saved centerlines, topology and radii. Source voxels and file paths stay
out of the map. Projection overlap alone does not establish a connection.

When comparing trees, check unmatched tips on both sides and the direction
toward the root at shared interior locations. From the scripts directory,
`import atlas_trace` then `from atlas_agent.tracing import TracingSession`.
Read `TracingSession.open(project, branch=name).snapshot()` for `xyzr`,
`parents` and directed `edges`. Indices are local to each snapshot. Compare
by position and continuity. Copies can have identical shafts with the
opposite attachment. Independent traces can have different node spacings.

## Live tracing and review

Read [the live workflow](references/live.md) before working in Atlas.
Use one editable copy per writer. Inspect the complete arbor against the
full volume to establish ownership. Use depth profiles and local sections
to resolve contacts. Compare independent native seed fits and guided edits.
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
