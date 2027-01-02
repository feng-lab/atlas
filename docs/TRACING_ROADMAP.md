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

See the [agent roadmap](AGENT_ROADMAP.md) for host integration and migration.

## Starting point

Atlas already supports [live tracing from Python](../python/atlas_agent/README.md#live-tracing-from-python).
The GUI and [Scene RPC](SCENE_SERVER.md#interactive-neuron-tracing) share
native fitting and SWC editing. RPC validates requests and guards live
edits. Keep project history, numerical comparisons and reviewer decisions
in the Python client. Keep reference scoring separate from tracing.

[Persistent tracing sessions](../python/atlas_agent/README.md#persistent-tracing-sessions)
now support independent SWCs, native trials, review decisions and offline
inspection. After an Atlas restart, the two [Gold166 development trees](TRACING_STUDIES.md#whole-neuron-study-on-gold166)
reopened with identical geometry and topology. Both an independent trial
and a trial with a host were replayed and accepted on private trees.
The original whole-cell reconstructions still required study-specific scripts.

The [portable tracing skill](../.agents/skills/atlas-tracing/SKILL.md)
gives a local agent the same Python workflow without requiring an Atlas chat
account or an Atlas-specific model provider. Saved projects support whole-tree
topology inspection and an interactive centerline map. The [whole-tree review trial](TRACING_STUDIES.md#blind-synthetic-trial-and-full-volume-review)
checked missing branches and terminal signal. A fresh agent recovered the
synthetic fork while avoiding a brighter crossing at another depth. It still
wrote image-specific analysis code.

The [withheld-branch study](TRACING_STUDIES.md#withheld-branches-in-a-complete-arbor)
found seed candidates for all four missing arms. The next check is to
select and connect native alternatives using the raw signal and retained
tree before comparing with any omitted path. Check for ambiguous contacts
and a premature stop even when a candidate is long.

## Implementation priorities

1. **Trace the whole neuron.** Start from the target soma or a confirmed
   shaft. Inspect the full volume, follow candidate exits, compare native
   seed fits and review connections. Keep faint or uncertain continuations
   available for guided tracing. Local views provide detail while the full
   arbor helps distinguish neighboring cells.
   **Check** that an agent can reconstruct and export a complete development
   neuron without writing specimen-specific tracing code.
2. **Compare independent trees.** Locate missing branches, differing
   attachments and duplicated shafts. Check unmatched tips on both sides
   and compare routes from shared interior points to the soma. Preserve
   alternative placements and their evidence when ownership is uncertain.
   **Check** that the comparison finds the known disputes on
   [slice15](TRACING_STUDIES.md#whole-neuron-study-on-slice15) and the
   [reversed Gold166 attachment](TRACING_STUDIES.md#whole-neuron-study-on-gold166)
   without supplying disputed coordinates, node IDs or a human reference.
3. **Simplify handoff and review.** Let someone start with a target in Atlas
   and resume with a fresh agent. Keep human review and correction available
   in Atlas.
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
