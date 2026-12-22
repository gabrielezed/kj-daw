# Compatibility and acceptance

| Contract to preserve | Required evidence before promotion |
| --- | --- |
| Project format 1 | Read known fixture and malformed examples, round-trip UTF-8, preserve IDs and allocator, reject unknown version |
| Project formats 2 and 3 | Read the format 2 linked-source fixture and migrate by copy with identical reference WAV. Round-trip format 3 maps, IDs and allocators. Reject missing, duplicate or invalid timing records. |
| Project format 4 | Migrate formats 1–3 by copy with identical mono WAV. Reject invalid instrument types and parameters, mixer and master values. Verify new state against the process-interruption suite and shared history. |
| Project format 5 and device providers | Preserve formats 1–4, compare historical mono and Copper Coast stereo PCM against the verified pre-provider build. Exercise missing and restored providers and opaque state, typed transactions, a test-only device in the real descriptor editor and independent SDK, and a core link without production providers. |
| Project format 6 and immutable audio | Preserve the format 5 golden file and WAV. Verify content digests, missing and corrupt states, independent aliases, lossless managed storage, portable Save As, process interruption, resource binding with a test provider and exact candidate parity. |
| Project format 7 and multi-instrument patterns | Read formats 1–6, preserve canonical source identity, lane order, track binding, lengths, links and independent copies. Exercise mixed clip and pattern scheduling, persistence, scoped discovery and shared rack and Piano Roll note edits. [Contract](../engineering/channel-rack.md) |
| Format 8 and routing | Preserve format 1–7 WAVs, exercise native and retained summation, bypass, independent send, clipping order, missing effects, invalid edits, rollback, SDK preview and real mixer controls. [Evidence](../verification/windows-routing.md) |
| Timing maps | Independent rational endpoint oracle, meter grid and bar snap, GUI/IPC/MCP saved project parity, candidate/committed render parity and accepted tick preservation during active edits. [Verification](../verification/windows-musical-timeline.md) |
| Recoverable publication | [Process interruption suite](../verification/windows-project-recovery.md) for native writer coordination, both recoverable versions, failure preservation and idempotent cleanup |
| Transaction | Same snapshot after failure, one success for two writers on one base, preview equality, undo/redo and ID non-reuse |
| Headless route | Discovery declarations match supported command variants, preview/save/reopen parity and invalid output preservation |
| Windows live route | Registry parity, revision-bound pages, read/write pairing, shared preview/commit/history, malicious or stale input rejection, project replacement, and an independent external client against the desktop |
| Offline audio | Sample boundaries, velocity and concurrent-note summation, PCM container properties |
| Local production WAV export | Byte parity with the prior renderer, independent container and rational endpoint checks, long playback/export and excerpt parity, and preservation of existing output on cancellation, conflict and process interruption. [Verification](../verification/windows-production-export.md) |
| Musical history (API-008) | [Windows checks](../verification/windows-musical-history.md) for stale bases and tokens, explicit scopes, editor guards, rollback, restored audio, reference-only removal, historical render and reopened variants. Preserve ordinary undo and all previous discovery profiles. |
| Full API coverage | [Coverage assessment](coverage-assessment.md) recorded, every persistent field readable, `[coverage]` contract tests and the MCP workflow for the feature. Gaps tracked in the backlog. |
| Desktop actions | [Interaction inventory](../design/interaction-model.md), [shared API](../specifications/05-universal-api.md) and desktop workflow check for supported edits. Preserve command parity and document each action in the [coverage matrix](../engineering/api-coverage.md). Record component, OS-routed and owner interaction evidence separately. |
| Plugin/session compatibility | Verify format/OS combinations individually and include missing-plugin reopen and restored state |

The active project format is version 17 (adds optional linear tempo ramp flags per [ADR-043](../decisions/0043-continuous-tempo-ramps.md); format 16 migrates by copy with identical audio). Document each supported migration and expected data preservation separately. If a candidate switches a mandatory row from PASS to FAIL, preserve both artifacts and the fixture, isolate the regression and fix it before promotion.

API-004 keeps project and operation versions at 1. The additive [audio extension](../engineering/render-analysis.md) uses exact audio scopes and immutable sources. Existing WAV output, older desktop negotiation and legacy pairing remain covered by [Windows verification](../verification/windows-render-analysis.md).

For [retained processing](../decisions/0021-retained-processors.md), preserve native golden audio and require partition, latency, excerpt, retirement and cancellation evidence. Preserve the [owner-thread and external client matrix](../verification/windows-processor-lifecycle.md) before admitting adapters.

For [interactive hosting](../decisions/0023-vst3-instrument-admission.md), exercise complete sparse discovery, independent inventory and override limits, a near-limit preset, missing-device round trips and restoration provenance. Require a live signal change before release, one history entry, no processor reconstruction for an ordinary supported gesture, candidate isolation, conflict handling and independent preset restoration. Keep simulated editor input distinct from owner listening.

Require preview withdrawal after failed capture and discard, conservative replacement after hidden changes, and independent MCP discovery with a full descriptor inventory. Verify that pending previews never claim the committed revision.

## Track hierarchy and audio

API 1 routing adds `tracks.add-child parent:trackId name:string` and `tracks.set-audio track:trackId asset:audioAssetId start:tick`. Use a manifest ID or clear with asset and start both zero. Read `parent`, `audioAsset` and `audioStart` via `routing.list`. `tracks.set-parent track:trackId parent:trackId` moves a track with its subtree under another track, or to the root end with parent zero, as one undoable edit. Cycles and hierarchies deeper than eight levels are rejected ([ADR-027](../decisions/0027-track-reparenting.md)). Remote calls cannot import local paths. Verify preview and revision checks, an atomic batch with undo and redo, rejected orphaning, format 8 migration and format 9 reopen. See [Windows evidence](../verification/windows-workspace.md).

Check native float WAV, nonfinite sample rejection and mixed-codec import with undo, redo, reopen and full stereo export. Double-click BPM on a later segment, edit and undo without altering the initial point. See [Windows checks](../verification/windows-workspace.md#inline-bpm-and-full-song-import).

## Audio regions and processor effects

Format 10 ([ADR-028](../decisions/0028-audio-regions-and-track-order.md), [ADR-029](../decisions/0029-processor-effects.md)): migrate format 9 placements into one whole-file region and preserve their render. Reject overlapping, out-of-asset and unsorted regions. Verify region and clip splits, cross-track moves, trims and `tracks.move` with preview, undo, redo and reopen. For processor effects verify discovery, insert state round trips, missing providers as pass-through with preserved state, kernel/processor parameter separation, track and group lanes, bypass and reset, master chain round trips at channel 0, and a real VST3 effect through scan, admission, rendering, editor attachment and live input monitoring (`vst3-effect-workflow`).

Test old Sampler schema 1 and 2 playback and schema 3 marker order, mono sum of stereo samples from schemas 1 to 3, rejection, preview, history and reopen. Check native effect discovery, impulse responses, automation delivery and clearing. Compare streamed and contiguous transient results including stereo boundary attacks.
