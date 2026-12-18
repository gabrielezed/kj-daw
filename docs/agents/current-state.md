# Current implementation

| Area | Status | Evidence or boundary |
| --- | --- | --- |
| C++20 build | Implemented | Core and provider targets have independent links, with desktop-independent CLI and opt-in JUCE application. [Module graph](architecture.md) |
| Musical state | Single-source clips and multi-instrument patterns | Reusable sources, ordered instrument bindings, linked and independent duplication, whole-pattern placements, stepped tempo and meter maps. [Patterns](../engineering/channel-rack.md), [timing](../engineering/timing-maps.md) |
| API | Windows L3 and L5 for sample and MIDI production | Routing discovery has 73 operations. Pattern discovery retains 63. Earlier discovery keeps its 48-, 45-, 44-, 37- and 29-operation profiles. Preview, commit and history share the same transitions. [Coverage](../engineering/api-coverage.md) |
| Transactions and undo | Implemented for the slice | Preview, stale-base rejection, atomic commit and in-memory undo/redo. Persistent revisions, diff and variants are specified. |
| Project storage | Format 8 with format 1–7 migration | Pattern relationships, SHA-256 audio objects, portable companion store, recovery and exact-content restore. [Assets](../engineering/audio-assets.md), [formats](../engineering/project-formats.md) |
| Audio | Static device providers, [serial stereo routing](../verification/windows-routing.md) and streamed WAV | Reference Sine, Poly Synth and Sampler are separate providers. Long arrangement playback and export share the production mixer and a bounded tail-aware schedule. Retained analysis has independent budgets. [Local export](../engineering/production-export.md) |
| Retained audio | RT-001 PARTIAL | [Owner-affine preparation, audition, offline jobs and shutdown verified](../verification/windows-processor-lifecycle.md). [Windows x64 VST3 hosting checkpoint](../verification/windows-vst3-instruments.md) enables the first admitted instruments. PLUGIN-001 VERIFY for admitted interactive instruments. Owner review remains open. |
| Desktop | Windows sample and MIDI production workspace | Channel Rack and Piano Roll edit the same notes. The arrangement can repeat whole patterns, save independent fills and export through the stereo mixer. [Walkthrough](../engineering/channel-rack.md#desktop-walkthrough) |
| Agent integration | Authorized Windows L5 slice implemented | Separate MCP adapter exposes revisioned MIDI, runtime controls and scoped audio feedback. Scripting and the extension SDK remain planned. [Transport verification](../verification/windows-transport.md) |

[Requirements and check mapping](../specifications/README.md) · [Milestones](../roadmap/README.md)

[Pending owner acceptance](../verification/owner-acceptance.md)

[Engineering questions](../wiki/README.md) trace the integrated baseline and the separate ROUTE-001 candidate. The [desktop audit](../design/audit.md) and [proposed layouts](../design/layouts.md) add no application behavior, API or acceptance.

[Group-only save and close checks](../verification/windows-routing.md#group-only-close-regression) passed on the routing candidate. [UX-001](../roadmap/backlog.md) awaits integration.
