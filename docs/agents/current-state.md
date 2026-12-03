# Current implementation

| Area | Status | Evidence or boundary |
| --- | --- | --- |
| C++20 build | Implemented | Seven static module targets, desktop-independent CLI and opt-in JUCE application. Windows validation is recorded in [verification](../verification/README.md). |
| Musical state | Implemented for single-lane MIDI | Reusable MIDI sources and track placements, linked and independent duplication, Make Unique, stepped tempo, meter maps and scoped persistent identities. [Patterns](../engineering/midi-patterns.md), [timing](../engineering/timing-maps.md) |
| API | Windows L3 and L5 for the MIDI slice | 37 registry commands, revision-bound source, placement and timing pages, preview, commit and shared undo/redo. Legacy live discovery retains its 29-operation schema. [Protocol](../engineering/live-protocol.md) |
| Transactions and undo | Implemented for the slice | Preview, stale-base rejection, atomic commit and in-memory undo/redo. Persistent revisions, diff and variants are specified. |
| Project storage | Format 3 with format 1 and 2 migration | Coordinated publication, [Windows process recovery](../verification/windows-project-recovery.md) and [copy-based migration](../engineering/project-formats.md). Owner recovery acceptance, physical power loss and asset storage remain open. |
| Audio | Reference playback and export implemented | Windows reference output via JUCE and scoped runtime control. Offline mono PCM16 WAV plus [revision-pinned rendering and time-domain analysis](../engineering/render-analysis.md). |
| Desktop | Windows MIDI workspace implemented | Arrangement, collapsible Conductor and Patterns, and source-aware piano roll share snapshots, edits and history. [Timeline verification](../verification/windows-musical-timeline.md), [pattern verification](../verification/windows-pattern-composition.md) and [MIDI verification](../verification/windows-midi.md) track technical and owner checks. |
| Agent integration | Authorized Windows L5 slice implemented | Separate MCP adapter exposes revisioned MIDI, runtime controls and scoped audio feedback. Scripting and the extension SDK remain planned. [Transport verification](../verification/windows-transport.md) |

[Requirements and check mapping](../specifications/README.md) · [Milestones](../roadmap/README.md)
