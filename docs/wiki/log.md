# Knowledge maintenance

## 2026-12-21

- Reconciled [clients](clients.md) with the Go MCP worker ([ADR-045](../decisions/0045-native-mcp-worker.md)) on `codex/native-mcp-worker`. The Python adapter is removed.

## 2026-12-20

- Reconciled [storage](storage.md) with HISTORY-002 increment 2 on `claude/project-thread-j5g56j`: three-way combination plan ([ADR-042](../decisions/0042-three-way-combination.md)).
- Reconciled [storage](storage.md) with HISTORY-002 increment 1 on `claude/project-thread-j5g56j`: semantic diff of two projects ([ADR-041](../decisions/0041-semantic-project-diff.md)).
- Reconciled [render](render.md) with live and MCP listening analyzers on `claude/project-thread-j5g56j`. Windows CI remains open.
- Reconciled [render](render.md) with ANALYSIS-001 increment 1 on `claude/project-thread-j5g56j`: headless listening analyzers ([ADR-040](../decisions/0040-listening-analysis.md)). Live and MCP exposure remain open.
- Reconciled [coverage](coverage.md) with the generated [desktop action manifest](../engineering/desktop-actions.md) (API-012) on `claude/project-thread-j5g56j`. Windows CI remains open.
- Reconciled [coverage](coverage.md) with API-012 on `claude/project-thread-j5g56j`: adapter tests compare every live method with its MCP route and permission. Windows CI remains open.
- Reconciled [coverage](coverage.md) with API-011 on `claude/project-thread-j5g56j`: provider queries are a live `devices.query` read and an MCP `kj_query` kind. Windows CI remains open.
- Reconciled [coverage](coverage.md) with API-010 on `claude/project-thread-j5g56j`: providers declare operations ([ADR-036](../decisions/0036-provider-semantic-operations.md)), invoked by `devices.invoke`, `inserts.invoke` and headless queries. Windows CI remains open; live and MCP queries are API-011.
- Reconciled [coverage](coverage.md) with the DEVICE-002 amendment of [ADR-039](../decisions/0039-device-parameter-semantics.md) on `claude/project-thread-j5g56j`: device rules apply once per touched device at the end of a batch. Windows CI remains open.
- Reconciled [coverage](coverage.md) with [ADR-039](../decisions/0039-device-parameter-semantics.md) on `claude/project-thread-j5g56j`: device parameters publish descriptions, conditions, constraints and automation capability (DEVICE-001). Windows CI and owner review remain open.
- Reconciled [coverage](coverage.md) with API-009 on `claude/project-thread-j5g56j`: routing items and asset rows report `levels` and `kj-headless item-levels` lists them. Windows CI remains open.
- Reconciled [coverage](coverage.md) and [clients](clients.md) with [ADR-038](../decisions/0038-host-rendered-derived-media.md) on `claude/project-thread-j5g56j`: `audio-regions.glue` renders and admits derived audio inside the host, the routing profile has 93 operations and receipts report `createdAssets`. ADR-038 accepted by the owner; Windows CI remains open (API-007).
- Reviewed [clients](clients.md), [coverage](coverage.md), [storage](storage.md) and [render](render.md) against b1fec5a and the [Windows evidence](../verification/windows-musical-history.md). PR #35 integrated at ced51b0. API-008 adds scoped history, isolated renders and a new authorization boundary on replacement. ADR-036 remains proposed.

- Owner direction: [agent-native architecture and full API coverage](../reference/owner-direction-2026-12-20.md). Added [coverage](coverage.md) from the source audit at 79bfdad. Reconciled [clients](clients.md) with the 92-operation routing profile and the complete audio item read (API-006). Constraints live in the [charter](../../PROJECT_VISION.md) and [API contract](../specifications/05-universal-api.md#full-api-coverage-invariant), not in the wiki.

## 2026-12-19

- AUDIO-002 takes and comping (ADR-034 phase 2), project format 16, `audio-regions.add-take`, `.select-take`, `.remove-take`.
- AUDIO-002 take gain and item normalization ([ADR-034](../decisions/0034-item-takes.md)), project format 15, `audio-regions.set-take-gain`.
- AUDIO-002 glue: Alt+G renders selected items into a new asset (`glue_regions`, `AssetMedia::create`). Item gain now also applies during a fade-in.
- AUDIO-002 item groups: project format 14, `audio-regions.set-group`, Control+G and Control+Shift+G.
- AUDIO-002 area copy: Control+C/X copy or cut the time selection; pasted audio items keep their properties and fades.
- AUDIO-002 time selection: ruler range selection, split/trim/delete contents of the range as one undo step (`Session::amend`) and arrow-key nudge of audio items.
- AUDIO-002 (first part): region fade-in and fade-out with equal-power curves, crossfades of overlapping regions, project format 12 and `audio-regions.set-fades`. See the [interaction model](../design/interaction-model.md) and [project formats](../engineering/project-formats.md).
- AUDIO-003 audio systems: ASIO (including ASIO4ALL) on Windows, JACK on Linux when available, remembered device settings and the driver control panel ([ADR-033](../decisions/0033-audio-device-systems.md)).
- AUDIO-002 item properties: gain, mute, reverse and colour (project format 13, `audio-regions.set-properties`), F2 Item Properties and Heal Splits.
- HISTORY-001 phase 2: undo and redo saved with the project and restored on reopen.
- HISTORY-001 phase 1: persistent checkpoints and variants in `PROJECT.kj.kj-history` ([ADR-032](../decisions/0032-checkpoints-and-variants.md)), the Versions panel and `kj-headless` version commands.
- UI: per-track heights and REAPER-style folder compact/collapse in the arrangement ([interaction model](../design/interaction-model.md)).
- AUTO-001: parameter automation for track volume and pan, group and master volume and processor plug-in parameters. Project format 11, `automation.set` and `automation.list`, automation mode in the [interaction model](../design/interaction-model.md), [project formats](../engineering/project-formats.md), [live protocol](../engineering/live-protocol.md) and the [agent skill](../../services/mcp-worker/skills/kj-daw/SKILL.md).
- Owner accepted [ADR-031](../decisions/0031-serial-compensation-proposal.md). Updated [playback](playback.md) and [render](render.md) for phase 1 compensation and seek reset. See [evidence](../verification/mix-002-compensation.md).
- Added arrangement clipboard and snap toggle shortcuts to the [interaction model](../design/interaction-model.md), `plugins.list` to the [live protocol](../engineering/live-protocol.md) and the [agent skill](../../services/mcp-worker/skills/kj-daw/SKILL.md).

- Reviewed integrated e76c0cc and the [master guard](../verification/windows-mix-foundation.md) at 9f70051. PR #18 covers workspace, storage, providers, editor, playback, render and evidence drift. [ADR-031](../decisions/0031-serial-compensation-proposal.md) remains proposed.

## 2026-12-18

- Compared 312dd7b with the routing candidate and inspected desktop tests, views and [evidence](../verification/windows-workspace.md). Updated [workspace](workspace.md) and [verification scope](evidence.md). No persistent or public change.

- Reviewed [workspace](workspace.md) against 231b8c7, the serial mixer contract and [group-only regression](../verification/windows-routing.md#group-only-close-regression). Physical dialog interaction remains open.

## 2026-12-17

- Ingested [owner direction](../../PROJECT_VISION.md) including the December 17 clarification, separate from [preset proposals](../design/layouts.md). Compiled ten [questions](README.md) against integrated 66e72f2. Compared implementation paths with clean e811f2a, identical under apps, modules, providers and tests. The new clarification and audit accompany this checkpoint.
- Reconciled [handoff](../agents/handoff.md) and milestone with merged PR 11. Earlier draft references in dated evidence retain their historical meaning.
- Update example. The [desktop foundation](../engineering/desktop-architecture.md) described limited mono export. Traced desktop publication to [production export](../engineering/production-export.md), checked [kernel](../../modules/audio/render.cpp) and [WAV results](../verification/windows-production-export.md), corrected the report and narrowed [render](render.md) and [evidence](evidence.md) to distinguish legacy mono. Rechecked plugin and loop exclusions against [interactive verification](../verification/windows-vst3-instruments.md).
- Corrected the last-clip-only claim in [timing maps](../engineering/timing-maps.md) after checking playback_extent and prepared tails against the production profile. Clarified bracketed gesture eligibility in [instruments](instruments.md).
- [Selective queries](../agents/wiki.md) checked against ADRs and profiles. Open dependency tension between the routing recommendation and incomplete RT-001 remains explicit in [evidence](evidence.md).
- Lint PASS on Windows PowerShell Core 7 via pwsh -File tools/check-wiki.ps1 after resolving three links to in-progress design files. Ten headers and 757 local link paths checked. Isolated negative cases rejected malformed ID, missing scope or sources, duplicate title and orphan. Manual review scoped to the claims above. No application suite rerun.

## 2026-12-18

- Reviewed draft PR #12 at a168ace4827bb4253989f470407f49454cc7887a against integrated 66e72f275ca6f628cd2716549a686a475f75fb3f. [Push](https://github.com/gabrielezed/kj-daw/actions/runs/50160169864) and [PR](https://github.com/gabrielezed/kj-daw/actions/runs/50160180164) matrices passed on the original head. They checked link paths only in the documentation step. The handoff now tracks the published draft and owner gate.
- Rechecked index questions, tracked path case and Reviewed commits. The graph specification, mixer kernel and ADRs 022–023 still support the playback and evidence pages. Workspace proposals confer no implementation or acceptance. Parsed four SVGs and matched the audit executable and five archived PNG hashes. No application source changes or new runtime tests. Retain the implementation review baseline.
- PASS on Windows PowerShell Core 7.7.0 with the documentation follow-up applied to a168ace. `pwsh -NoProfile -File tools/check-docs.ps1` checked ten pages and 757 local link paths once. An isolated one-page copy passed, then failed as expected with a missing Reviewed field or a broken source link. SHA-256 for check-docs.ps1 is `6363ada3732684f01f240e4f1babd13114b16f618e29d04ac11d92ba0cc10a2d` and for check-wiki.ps1 is `674d025e88b37aaf6d306e3ba3cfb8466a8042543bdd4c4ff1faee854172e97e`.

## 2026-12-18 · Serial routing

Reviewed the routing changes since integrated 66e72f2 through 8ae4335 after [PR #12](https://github.com/gabrielezed/kj-daw/pull/12). Reconciled model, playback, storage, providers, render, clients, workspace and evidence with [ADR-024](../decisions/0024-serial-routing.md), command registration, execution paths and [observations](../verification/windows-routing.md). The design presets remain proposals. No update to owner direction or instrument checkpoint eligibility. Physical transition testing remains open.

PASS PowerShell 7.7.0 documentation workflow with 10 knowledge pages and 801 relative link paths. Checked reviewed revisions against the routing branch. Native QA and owner listening remain open.

Reviewed model, playback, storage, clients, workspace and evidence against ed4982c for [track lanes](../decisions/0025-track-lanes.md) and routing discovery.

Reviewed workspace, storage and evidence at 62f61ff for active tempo editing and desktop audio normalization. See [Windows checks](../verification/windows-workspace.md#inline-bpm-and-full-song-import).

## 2026-12-19 · Editing, effects and docked mixer

Reconciled workspace, storage and playback with [ADR-028](../decisions/0028-audio-regions-and-track-order.md) and [ADR-029](../decisions/0029-processor-effects.md) on `claude/project-thread-l6hkr6`. Reviewed SHAs are unchanged until the branch is integrated. Owner review, listening and native input checks remain open.

## 2026-12-19 · Automatic plug-in discovery and owned windows

Reconciled instruments and storage with [ADR-030](../decisions/0030-automatic-plugin-discovery.md) on `claude/cloud-continuation`: discovery is automatic and a discovered plug-in loads without confirmation on first use or when a project uses it. Reviewed SHAs are unchanged until the branch is integrated. Windows checks are listed in the [cloud continuation record](../archive/cloud-continuation.md).
