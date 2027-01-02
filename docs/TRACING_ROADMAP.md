# Neuron tracing in Atlas

**Goal.** Match or exceed independent human tracers on a selected neuron,
including in volumes with multiple neurons. First establish which branches
belong to the target and how they connect. Check branch point locations,
centerlines and approximate radii separately. Use a known soma location as
a landmark. Its SWC outline and internal links may be schematic.

Treat every reconstruction, including a Gold166 annotation, as a hypothesis.
When two disagree, inspect the raw image, depth, geometry and continuity of
both alternatives. Record unresolved choices. Give agents room to test many
seeds and edits. Measure computation and reviewer effort separately and
prioritize reconstruction quality.

## Starting point

Atlas already supports [live tracing from Python](../python/atlas_agent/README.md#live-tracing-from-python).
The GUI and [Scene RPC](SCENE_SERVER.md#interactive-neuron-tracing) share
native fitting and SWC editing. RPC validates requests and guards live
edits. Keep project history, numerical comparisons and reviewer decisions
in the Python client. Keep reference scoring separate from tracing.

The [development studies](TRACING_STUDIES.md) used additional scripts
to coordinate agents and assemble whole trees. The next milestone is a
project another agent can resume after Atlas restarts.

## Implementation priorities

1. **Persistent tracing sessions.**
   Record the image identity, channel, spacing,
   target marker, SWC snapshots and seed trials with their parameters and
   review decisions. Give each writer an independent working tree.
   **Check** that a fresh client can reopen a project, verify the source,
   recover the trees and evidence, and continue editing after an Atlas restart.
   Reject stale edits and protect unrelated work.
2. **Trace the whole neuron.** Start from the target soma or a confirmed
   shaft. Inspect the full volume, follow candidate exits, compare native
   seed fits and review connections. Keep faint or uncertain continuations
   available for guided tracing. Local views provide detail while the full
   arbor helps distinguish neighboring cells.
   **Check** that an agent can reconstruct and export a complete development
   neuron without writing specimen-specific tracing code.
3. **Compare independent trees.** Locate missing branches, differing
   attachments and duplicated shafts. Check unmatched tips on both sides
   and compare routes from shared interior points to the soma. Preserve
   alternative placements and their evidence when ownership is uncertain.
   **Check** that the comparison finds the known disputes on
   [slice15](TRACING_STUDIES.md#whole-neuron-study-on-slice15) and the
   [reversed Gold166 attachment](TRACING_STUDIES.md#whole-neuron-study-on-gold166)
   without supplying disputed coordinates, node IDs or a human reference.
4. **Make the workflow available to a new agent.** Document the Python
   operations and expose them through agent tools and the CLI. Keep human
   review and correction available in Atlas.
   **Check** that a fresh agent can start from an image and a target marker,
   hand off a project and deliver a reviewed SWC with the remaining questions
   using only the documented workflow.

## Evaluation

Freeze the reconstruction and decisions before opening annotations.
Use the [pair scoring protocol](TRACING_STUDIES.md#scoring-a-pair) and
[branch comparison](TRACING_STUDIES.md#branches-with-different-terminal-extents)
on a fresh development image. Compare the reviewed tree with each independent
submission and review disagreements against the original signal. Reserve
independent acquisition groups for the final comparison.

### Test human-level performance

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
