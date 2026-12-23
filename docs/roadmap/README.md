# Vertical milestones

See the [active milestone](active-milestone.md) and [persistent backlog](backlog.md) for current delivery and acceptance.

Dependency order: verified project slice → namespace/time and persistence decisions → licensed desktop/device path → real-time playback/editing → production graph and plugin hosting. The scripting/agent and revision tracks can advance against shared commands and offline render. They converge on an authorized end-to-end editing and listening workflow.

| Milestone | Prerequisite and deliverable | Acceptance and risk |
| --- | --- | --- |
| Baseline | Recovery tag, charter, strict build, headless create/edit/reopen and reference export | Tiers 1–3, recovery evidence and truthful limits. Copy cost and format debt tracked. |
| Editable timing and project identity | Time/identity ADR and measured data limits. Implement tempo/meter maps and source/placement semantics with migrations. | Golden round trips, rational oracle and ownership tests. Preserve note timing and IDs. |
| Desktop MIDI vertical slice | Windows JUCE workspace, reference playback and edit/export workflow implemented. | See [desktop verification](../verification/windows-desktop.md). Native monitor DPI, screen-reader support, underrun profiling and owner acceptance remain open. |
| Files, routing and recording | Device bridge, asset and recovery contracts. Audio import/record, mixer and offline export at a selected revision. | Interrupted save/recovery, multi-channel alignment and serial PDC fixtures. |
| Plugins and scheduling | Known-good serial graph, isolated scanner, pinned format terms. Parameter automation and a parallel executor. | Compare serial/parallel output, measure budgets and rehearse missing-plugin/noisy-node scenarios. |
| Semantic history | Project namespaces and history/asset contracts. Checkpoints, variants, selective integration and conflict display. | Reopen branches, preserve dependencies, listen to alternatives and protect unrelated edits. |
| Agent-native production | Capability model, isolated scripting, official SDK, render and analysis endpoints. | Blank-client and real-agent acceptance, cancellation and authorization denial. |
| Production release | Agreed support targets plus compatibility, packaging and end-to-end workflows. | Clean-device install, long sessions, musician acceptance and regression evidence at matching provenance. |

Update the domain contracts, compatibility rows, working-state map and verification at each milestone. Prioritize identity, file recovery and callback plan handoff before broader editor and host work. Product scope remains governed by the [charter](../../PROJECT_VISION.md).

## Strategic priorities

Owner direction of [December 20, 2026](../reference/owner-direction-2026-12-20.md). The differentiating goals are first-class roadmap objectives in this order, alongside the approved professional mixing, recording, mastering and electronic production work:

1. Complete universal API and MCP coverage.
2. General-purpose musical scripting and a developer-friendly SDK.
3. Agent-accessible musical checkpoints, variants, semantic comparison and combination.
4. Revision-scoped audio analysis and feedback.
5. Advanced dependency-aware multicore audio processing.
6. A complete professional DAW experience without mandatory AI.

Conventional DAW features continue, but each one passes the [coverage assessment](../agents/coverage-assessment.md) before it is complete, so the gap does not grow while the differentiating goals advance.

## Coverage remediation sequence

Each step is a separate reviewable increment with its own branch and acceptance.

| Step | Backlog | Deliverable | Why this order |
| --- | --- | --- | --- |
| 1 | API-COV-001, API-006 | Coverage invariant, gate, audit, `[coverage]` checks, complete audio item reads | Stops new gaps and closes the read gap the agent skill already depended on |
| 2 | API-008 | Live and MCP checkpoints and variants | Strategic priority 3 and agent-reachable persistence; the storage already exists |
| 3 | API-007, API-009 | Public glue and item level observation | Remaining GUI-only audio item work |
| 4 | DEVICE-001, DEVICE-002 | Richer parameter contract and batch-level device validation | Device depth for every provider before new sampler features |
| 5 | API-010, API-011 | Provider-defined semantic operations ([ADR-036](../decisions/0036-provider-semantic-operations.md)), with live and MCP queries | Needed before root detection, transient slicing and presets |
| 6 | API-012 | Automated action manifest and inventory and field parity checks | Makes the gate mechanical |
| 7 | SCRIPT-001, SDK-001 | Lua runtime packages S1 to S5 of the [specification](../specifications/12-scripting-runtime.md), then the generated SDK | Strategic priority 2, built on a complete operation surface |
| 8 | HISTORY-002, ANALYSIS-001 | Semantic comparison and combination; extended analysis | Strategic priorities 3 and 4 |
| 9 | ENGINE-001 | Dependency-aware multicore scheduling | Strategic priority 5, after RT-001 robustness |
