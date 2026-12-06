# Current implementation

| Area | Status | Evidence or boundary |
| --- | --- | --- |
| C++20 build | Implemented | Seven static module targets, desktop-independent CLI and opt-in JUCE application. Windows validation is recorded in [verification](../verification/README.md). |
| Musical state | Implemented for single-lane MIDI | Reusable MIDI sources and track placements, linked and independent duplication, Make Unique, stepped tempo, meter maps and scoped persistent identities. [Patterns](../engineering/midi-patterns.md), [timing](../engineering/timing-maps.md) |
| API | Windows L3 and L5 for MIDI production | Production discovery has 44 operations and revision-bound track instrument and mixer pages. Existing discovery retains its 37- and 29-operation schemas. Preview, commit and history share the same state transitions. [Protocol](../engineering/live-protocol.md) |
| Transactions and undo | Implemented for the slice | Preview, stale-base rejection, atomic commit and in-memory undo/redo. Persistent revisions, diff and variants are specified. |
| Project storage | Format 4 with format 1–3 migration | Coordinated publication and [copy-based migration](../engineering/project-formats.md) preserve timing and historical reference WAV. Owner recovery acceptance, physical power loss and asset storage remain open. |
| Audio | Native instruments and serial stereo processing | Reference Sine and Poly Synth, track and master controls, stereo PCM16, scoped signal meters and [revision-pinned mono/stereo jobs](../engineering/render-analysis.md). |
| Desktop | Windows MIDI production workspace | Arrangement, Conductor, Patterns, source-aware piano roll, track instrument editor and collapsible Mixer share the workspace and history. [Production workflow](../engineering/native-production.md#desktop-walkthrough), [verification](../verification/windows-native-production.md) |
| Agent integration | Authorized Windows L5 slice implemented | Separate MCP adapter exposes revisioned MIDI, runtime controls and scoped audio feedback. Scripting and the extension SDK remain planned. [Transport verification](../verification/windows-transport.md) |

[Requirements and check mapping](../specifications/README.md) · [Milestones](../roadmap/README.md)
