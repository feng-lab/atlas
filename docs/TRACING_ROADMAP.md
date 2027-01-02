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

## How we develop tracing

Build reusable operations into the documented Python library, CLI and
portable skill first. Exercise them on saved projects before starting a
new reconstruction. Run tracing studies through the same interfaces users
receive. Keep specimen details, reference annotations and evaluation code
separate from the tracing workflow.

When a study exposes a gap, isolate it with the smallest useful case.
Bring the improvement back into the framework, add a regression check and
repeat the affected step through the public interface. A local workaround
alone leaves the problem open. Use the completion checks below to decide
when to move on.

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
topology inspection and [private 3D captures](../.agents/skills/atlas-tracing/references/live.md#inspect-in-3d). The [whole-tree review trial](TRACING_STUDIES.md#blind-synthetic-trial-and-full-volume-review)
checked missing branches and terminal signal. A fresh agent recovered the
synthetic fork while avoiding a brighter crossing at another depth. It still
wrote image-specific analysis code.

The [command workflow](../.agents/skills/atlas-tracing/references/live.md#trace-and-review-through-the-commands)
now supports multi-seed trials, guided extensions, image checks, reviewed
attachments and comparison. The [framework checks](TRACING_STUDIES.md#portable-framework-checks)
cover the synthetic fork and known disagreements in two whole neurons.
Finding a seed or a matching segment does not establish ownership.

The [first complete development reconstruction with the skill](TRACING_STUDIES.md#whole-neuron-trial-with-the-portable-skill)
started with an image and a soma landmark. It exercised the whole workflow
through export. The trial added source overlays, batched depth checks,
checkpoint recovery and independent seed replay to the package. A second
reader found a missed branch. Several connections still need adjudication.

## Implementation priorities

1. **Guide a path through multiple landmarks.** A single distant target can
   divert the fit onto a brighter neighbor. Repeated short edits require
   the tracer to identify a new parent after each change. Preserve native
   fitting and make the sequence reviewable before changing the host.
   **Check** that a path through a crossing retains the selected landmarks,
   that the preview matches the accepted geometry and that rejection or
   an intervening edit leaves the saved host intact.
2. **Review independent trees.** The geometric comparison finds the known
   attachment disputes in saved trees without supplied sites or annotations.
   Use those findings to inspect the source, check for duplicate shafts and
   preserve alternative placements when ownership remains uncertain.
   **Check** that a reviewer can locate, evaluate and record a disputed
   attachment with the packaged tools.
3. **Simplify handoff and review.** Let someone start with a target in Atlas
   and resume with a fresh agent. Keep human review and correction available
   in Atlas.
   **Check** that a fresh agent can start from an image and a target marker,
   hand off a project and deliver a reviewed SWC with the remaining questions
   using only the documented workflow.

## Later work

**Persistent, independent rendering sessions in one Atlas process.** Revisit
this when repeated private exports or concurrent reviewers spend significant
time and memory reopening the same image. Share loaded image resources
while each agent keeps its own camera, rendering settings and SWC overlays.
Keep the desktop view and unsaved edits independent of every session.

Compare repeated captures with the current private renderer. Check that two
agents can alternate views of the same volume, change overlays and close
either session without affecting the other's images or the desktop. Measure
memory use, time to the next capture and resource release on disconnect.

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
