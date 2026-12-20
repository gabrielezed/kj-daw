# Current implementation

| Area | Status | Evidence or boundary |
| --- | --- | --- |
| C++20 build | Implemented | Core and provider targets have independent links, with desktop-independent CLI and opt-in JUCE application. [Module graph](architecture.md) |
| Musical state | Single-source clips and multi-instrument patterns | Reusable sources, ordered instrument bindings, linked and independent duplication, whole-pattern placements, stepped tempo and meter maps. [Patterns](../engineering/channel-rack.md), [timing](../engineering/timing-maps.md) |
| API | Windows L3 and L5 for sample and MIDI production | Routing discovery has 92 operations. Pattern discovery retains 63. Earlier discovery keeps its 48-, 45-, 44-, 37- and 29-operation profiles. Preview, commit and history share the same transitions. [Coverage](../engineering/api-coverage.md) |
| Transactions and undo | Implemented for the slice | Preview, stale-base rejection, atomic commit and in-memory undo/redo. Desktop and headless checkpoints and variants share [ADR-032](../decisions/0032-checkpoints-and-variants.md) storage. Saved undo is digest-bound. Semantic diff remains planned. |
| Project storage | Format 16 with format 1–15 migration | Pattern relationships, SHA-256 audio objects, portable companion store, recovery and exact-content restore. [Assets](../engineering/audio-assets.md), [formats](../engineering/project-formats.md) |
| Audio | Static device providers, [serial stereo routing](../verification/windows-routing.md) and streamed WAV | Reference Sine, Poly Synth and Sampler are separate providers. Long arrangement playback and export share the production mixer and a bounded tail-aware schedule. Retained analysis has independent budgets. [Local export](../engineering/production-export.md) |
| Retained audio | RT-001 PARTIAL | [Owner-affine preparation, audition, offline jobs and shutdown verified](../verification/windows-processor-lifecycle.md). [Windows x64 VST3 hosting checkpoint](../verification/windows-vst3-instruments.md) enables the first admitted instruments. PLUGIN-001 VERIFY for admitted interactive instruments. Owner review remains open. |
| Desktop | Windows sample and MIDI production workspace | Channel Rack and Piano Roll edit the same notes. The arrangement can repeat whole patterns, save independent fills and export through the stereo mixer. [Walkthrough](../engineering/channel-rack.md#desktop-walkthrough) |
| Agent integration | Authorized Windows L5 slice implemented | Separate MCP adapter exposes revisioned MIDI, runtime controls and scoped audio feedback. Scripting and the extension SDK remain planned. [Transport verification](../verification/windows-transport.md) |

[Requirements and check mapping](../specifications/README.md) · [Milestones](../roadmap/README.md)

[Pending owner acceptance](../verification/owner-acceptance.md)

[Engineering questions](../wiki/README.md) cover integrated ROUTE-001 including [group-only close checks](../verification/windows-routing.md#group-only-close-regression). [UX-001](../verification/windows-workspace.md) adds Production, Mixing, a floating rack and [nested tracks with WAV playback](../decisions/0025-track-lanes.md) integrated through PR #14. Owner review remains open.

[MIX-002 Windows checks](../verification/windows-mix-foundation.md) cover master-only save protection and prepared timing readouts. [ADR-031](../decisions/0031-serial-compensation-proposal.md) is accepted and phase 1 of compensation and DSP reset is [implemented](../verification/mix-002-compensation.md) pending Windows checks.

On 62f61ff, double-click the active BPM to edit. Desktop audio import supports PCM and float WAV, FLAC, MP3, Vorbis and AIFF under a shared 2 GiB resident budget. See [Windows checks](../verification/windows-workspace.md#inline-bpm-and-full-song-import).

The workspace now starts dark with Rack and Patterns closed, also when older preferences saved them open, and closes both when a project is replaced. The empty grid has no drop prompt. Dragging a track header onto another track nests it with its subtree through `tracks.set-parent`. See [nesting checks](../verification/windows-workspace.md#dark-startup-and-track-nesting).

Integrated with PR #16 (UX-002), format 10 adds audio regions with split, trim and cross-track moves, mature peak and RMS waveforms, header-drag track reordering, S to split, a wider Ctrl+wheel zoom and New Project confirmation ([ADR-028](../decisions/0028-audio-regions-and-track-order.md)). Track, group and master FX chains host built-in kernels and admitted VST3 effects with plug-in editors ([ADR-029](../decisions/0029-processor-effects.md)). Ctrl+M docks the mixer under the arrangement, and Producer and Sound Engineer layout presets are selectable from the top bar.

Integrated with PR #17, zoom keeps the yellow play cursor in place, FX chains, plug-in editors, dialogs and alerts float over the main window so KJ has one taskbar and Alt+Tab entry, and VST3 plug-ins are discovered automatically and load on first use without an approval step ([ADR-030](../decisions/0030-automatic-plugin-discovery.md)). Windows CI and the owner's test of the Release build passed; remaining manual checks are listed in the [cloud continuation record](../verification/cloud-continuation.md).

The Sampler is at schema 2 ([ADR-035](../decisions/0035-sampler-editing.md)): frame-accurate start, end and loop markers dragged over a large waveform, with knobs and LEDs in grouped panels in the instrument editor, transpose, fine tune and keyboard tracking, sustain loops with crossfade, reverse, ADSR, fades, velocity sensitivity, slices and cubic interpolation. Schema 1 projects migrate and render identically. Windows listening and DPI checks are pending. [Sampler](../engineering/native-sampler.md)

Full API coverage is a permanent owner constraint from [December 20, 2026](../reference/owner-direction-2026-12-20.md) (API-COV-001). The [audit](../engineering/api-coverage.md#full-coverage-audit-december-20-2026) confirmed three GUI-side gaps: Glue (API-007), checkpoints and variants without live or MCP access (API-008) and item levels for normalization (API-009). The incomplete audio item read is fixed (API-006, pending the Windows MCP run). Sampler programmability is complete for its current controls; the descriptor contract still lacks semantics, constraints, dependencies and automation capability (DEVICE-001). Provider-defined operations are proposed in [ADR-036](../decisions/0036-provider-semantic-operations.md).
