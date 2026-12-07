# Current implementation

| Area | Status | Evidence or boundary |
| --- | --- | --- |
| C++20 build | Implemented | Core and provider targets have independent links, with desktop-independent CLI and opt-in JUCE application. [Module graph](architecture.md) |
| Musical state | Implemented for single-lane MIDI | Reusable MIDI sources and track placements, linked and independent duplication, Make Unique, stepped tempo, meter maps and scoped persistent identities. [Patterns](../engineering/midi-patterns.md), [timing](../engineering/timing-maps.md) |
| API | Windows L3 and L5 for sample and MIDI production | Resource-aware discovery has 48 operations and revision-bound asset, resource and mixer pages. Existing discovery retains its 45-, 44-, 37- and 29-operation schemas. Preview, commit and history share the same transitions. [Coverage](../engineering/api-coverage.md) |
| Transactions and undo | Implemented for the slice | Preview, stale-base rejection, atomic commit and in-memory undo/redo. Persistent revisions, diff and variants are specified. |
| Project storage | Format 6 with format 1–5 migration | SHA-256 audio objects and a portable companion store, with recovery and explicit exact-content restore. Missing assets and providers preserve their project identities. [Assets](../engineering/audio-assets.md), [formats](../engineering/project-formats.md) |
| Audio | Static device providers and serial stereo processing | Reference Sine, Poly Synth and Sampler are separate providers. Playback and production rendering share prepared note blocks. [Sampler contract](../engineering/native-sampler.md) |
| Desktop | Windows sample and MIDI production workspace | The Assets panel and descriptor-driven resource selector use the same history as Arrangement, Conductor, Patterns, Piano Roll and Mixer. [Walkthrough](../engineering/native-sampler.md#desktop-workflow) |
| Agent integration | Authorized Windows L5 slice implemented | Separate MCP adapter exposes revisioned MIDI, runtime controls and scoped audio feedback. Scripting and the extension SDK remain planned. [Transport verification](../verification/windows-transport.md) |

[Requirements and check mapping](../specifications/README.md) · [Milestones](../roadmap/README.md)
