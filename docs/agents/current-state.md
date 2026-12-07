# Current implementation

| Area | Status | Evidence or boundary |
| --- | --- | --- |
| C++20 build | Implemented | Core and provider targets have independent links, with desktop-independent CLI and opt-in JUCE application. [Module graph](architecture.md) |
| Musical state | Implemented for single-lane MIDI | Reusable MIDI sources and track placements, linked and independent duplication, Make Unique, stepped tempo, meter maps and scoped persistent identities. [Patterns](../engineering/midi-patterns.md), [timing](../engineering/timing-maps.md) |
| API | Windows L3 and L5 for MIDI production | Canonical device discovery has 45 operations and revision-bound device and mixer pages. Existing discovery retains its 44-, 37- and 29-operation schemas. Preview, commit and history share the same state transitions. [Protocol](../engineering/live-protocol.md) |
| Transactions and undo | Implemented for the slice | Preview, stale-base rejection, atomic commit and in-memory undo/redo. Persistent revisions, diff and variants are specified. |
| Project storage | Format 5 with format 1–4 migration | Provider-independent state and opaque bytes survive missing providers. [Copy-based migration](../engineering/project-formats.md) preserves musical identity. Owner recovery acceptance, physical power loss and asset storage remain open. |
| Audio | Static device providers and serial stereo processing | Reference Sine and Poly Synth are separate provider targets. The engine dispatches prepared note blocks and mixes track/master audio. [Provider lifecycle](../engineering/device-providers.md#control-and-audio-lifecycle) |
| Desktop | Windows MIDI production workspace | Arrangement, Conductor, Patterns, source-aware piano roll, track instrument editor and collapsible Mixer share the workspace and history. [Production workflow](../engineering/native-production.md#desktop-walkthrough), [ARCH-001 candidate](../verification/windows-device-providers.md) |
| Agent integration | Authorized Windows L5 slice implemented | Separate MCP adapter exposes revisioned MIDI, runtime controls and scoped audio feedback. Scripting and the extension SDK remain planned. [Transport verification](../verification/windows-transport.md) |

[Requirements and check mapping](../specifications/README.md) · [Milestones](../roadmap/README.md)
