# Current engineering handoff

The integrated baseline is `79bfdad6d7653d4d3591a16c77c888cc52321d7d` after [#33](https://github.com/gabrielezed/kj-daw/pull/33) (Sampler schema 2) and [#34](https://github.com/gabrielezed/kj-daw/pull/34) (typing keyboard). Resume [#35](https://github.com/gabrielezed/kj-daw/pull/35) for API-COV-001 and API-006. Start API-008 on a dedicated branch only after verified integration. The owner tested the Windows Release artifact and confirmed that VST3 effects work. Retain all branches, owner projects, listening archives and identified builds; no branch retirement is authorized.

1. [Merged PR #11](https://github.com/gabrielezed/kj-daw/pull/11) on codex/vst3-hosting extends the original retained fixture with [verified lifecycle source and results](../verification/windows-processor-lifecycle.md). Preserve both clean builds. Keep codex/vst3-hosting at ad44c89. No branch retirement authorized. Owner-authorized [PR #12](https://github.com/gabrielezed/kj-daw/pull/12) integrated both wiki checkpoints. Keep codex/wiki-workspace at 8467773.
2. PLUGIN-001 VERIFY on clean source e811f2a. Preserve the [identified Windows builds, results and limitations](../verification/windows-vst3-instruments.md). [Owner interaction and listening](../verification/owner-acceptance.md) remain pending. RT-001 remains PARTIAL for endurance, device coverage, physical underruns, dynamic timing and audible transitions. Keep MUSIC-INTELLIGENCE independent.
3. ROUTE-001 VERIFY integrated with [group-only close protection](../verification/windows-routing.md#group-only-close-regression). Preserve its remaining listening and device gates.
4. PR #15 entered the workspace branch and PR #14 integrated UX-001 at 0b8a58a. Keep its acceptance checks open. [Windows evidence](../verification/windows-workspace.md#dark-startup-and-track-nesting) identifies the dark startup and header-drag nesting follow-up on [merged #14](https://github.com/gabrielezed/kj-daw/pull/14). Use ux-tree-production for review. Check dark startup with Rack and Patterns closed, dragging tracks into tracks, double-click BPM and full-song import including MP3 padding. Test Explorer drop, nesting, rack focus and Save As with disposable copies. Retain the branch.
5. UX-002 and MIX-002 are integrated (PR #16, PR #17, [ADR-028](../decisions/0028-audio-regions-and-track-order.md) to [ADR-030](../decisions/0030-automatic-plugin-discovery.md)). Keep VERIFY for native DPI, keyboard, physical drag and owner listening. The owner's earlier report of an inaudible Pro-R 2 reverb was not reproduced; after the owner's December 19 test VST3 effects work.
6. Every push now uploads a Release `KJ-windows-x64-release` artifact from the `windows-package` CI job for owner testing.

## MIX-002 continuation

PRs #18 and #19 are integrated. Preserve the clean release and [MIX-002 Windows checks](../verification/windows-mix-foundation.md). [ADR-031](../decisions/0031-serial-compensation-proposal.md) was accepted by the owner for phased work. Phase 1 (edge compensation, render drain, transport epochs with owner-thread clears) is integrated; see [compensation](../verification/mix-002-compensation.md). Next phases: fresh-lease prepared epochs, loop-start priming, stage musical-context offsets, cascaded tails, timing invalidation and the shared ring pool. Investigate Pro-R 2 instance variability separately.

## Sampler schema 2

INST-002 is integrated ([ADR-035](../decisions/0035-sampler-editing.md)). Engine, migration and the generic waveform markers are covered by `[sampler]` unit tests and by the asset desktop workflow, run under Xvfb on Linux. Still needed on Windows: listening to loops, crossfades, slices and cubic interpolation, marker dragging with a real mouse and DPI scaling. Next candidates: a retained sampler processor for filter, choke, stereo output and pitch bend, then transient slicing and root detection as analysis extensions.

## Full API coverage

Owner direction of [December 20, 2026](../reference/owner-direction-2026-12-20.md) is recorded in the charter, AGENTS.md, the [API contract](../specifications/05-universal-api.md#full-api-coverage-invariant) and the [coverage assessment](coverage-assessment.md) gate. Work is on `claude/project-thread-j5g56j`. Verify `assets_workflow.py` (complete Sampler configuration and `item_state`) on the Windows CI MCP step. Then follow the [remediation sequence](../roadmap/README.md#coverage-remediation-sequence): API-008, API-007 and API-009, DEVICE-001 and DEVICE-002, then API-010 after owner review of ADR-036. Every new feature records a coverage assessment in its PR.

## Next checks

Review Concrete36 in Mixing and Arc in Production. Confirm long channel labels, keyboard focus after switches, screen-reader traversal, native DPI changes and listening with the owner. Keep physical evidence separate from synthetic captures. Dark is the default theme and light remains selectable.
