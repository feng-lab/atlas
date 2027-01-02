# Using Atlas with existing agents

A user should be able to ask their usual agent to trace a neuron or prepare
an animation, review the result in Atlas and resume with another agent or
a human. Keep the work usable when the model or host changes.

## What lives where

- The **agent host** manages credentials, provider requests, planning,
  tool calls, retries and delegation. Users with an API key configure it
  in their chosen host. A subscription or local model may work too.
  Never put a key in a skill, project, prompt or exported report.
- **Skills** teach a host the Atlas workflow. Start with a host that can
  read workspace instructions, run local commands and inspect files.
  Check image input separately before claiming visual review. A model API
  alone does not run local tools.
- **Atlas** owns native tracing, editing and rendering. Scene RPC checks
  requests and live revisions and calls the same operations as the GUI.
  Keep reusable calculations, project history and checks in ordinary
  libraries callable from Python, a CLI or tests without a model.
- **Projects** preserve source identity, complete trees, alternatives,
  reasons and evidence. Give each writer a working copy. Compare snapshots
  before adopting changes. Keep private data local unless the user approves
  sharing it with the provider. Even command output can enter a model request.

## Delivery and acceptance

1. **Portable tracing.** The [tracing skill](../.agents/skills/atlas-tracing/SKILL.md)
   supports native trials, resumable projects, offline inspection, maps
   and SWC export. Build it with the [packaging instructions](../python/atlas_agent/README.md#trace-neurons-with-an-existing-agent).
   Check the packaged copy outside the checkout. Scripted tool calls through
   OpenCode tested host integration only.
2. **Independent trials.** The [first blind synthetic trial](TRACING_STUDIES.md#blind-synthetic-trial-and-full-volume-review)
   passed with custom analysis. For each trial give a fresh agent the packaged skill, an unseen
   synthetic image, calibration, a target landmark and an output location.
   Withhold references, expected structure and scoring code. Verify the
   exported tree against the frozen project, then score attachments,
   missing and extra branches, tip and fork positions, centerlines and radii.
   Distinguish image inspection from numerical evidence. Repeat with a
   user-configured API host using synthetic data first. Record host, model,
   tool access, interventions, evidence and failure cases. Do not infer
   model quality from protocol tests.
3. **Whole-neuron reconstruction.** Follow the [tracing roadmap](TRACING_ROADMAP.md).
   First review signal leaving the complete arbor and the support around
   its ends. Then compare independent trees and preserve competing
   attachments. Complete real cases without specimen-specific tracing code.
   Evaluate blind cases separately from familiar development images.
   Review disagreements with the raw volume before drawing conclusions
   about human performance. Accuracy comes first.
4. **Scene and animation migration.** [Timeline range planning](AGENTS_GUIDE.md#preview-timeline-changes-from-python)
   now works independently of chat. The existing tools use the same code.
   Continue with scene inspection and camera checks. Provide an animation skill
   once a user can inspect a scene, plan and check edits, verify camera
   paths and keyframes by readback, preview, save and export. Check consent
   for captures and writes, including nested operations, against the same
   scenarios used by the existing client.
5. **Retire the built-in chat loop** once those workflows pass outside it.
   Document replacements for existing commands, test benchmark imports
   and reopen existing projects, scenes and animations. Remove provider
   routing, conversation management and orchestration only after this
   migration. Keep the local client library available independently.

Consider a small local MCP adapter if repeated use shows a concrete need
for a persistent connection, target selection or review handoff. Reuse the
same operations and permission checks across hosts.
