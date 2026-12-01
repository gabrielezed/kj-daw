# Current implementation

| Area | Status | Evidence or boundary |
| --- | --- | --- |
| C++20 build | Implemented | Seven static module targets, desktop-independent CLI and opt-in JUCE application. Windows validation is recorded in [verification](../verification/README.md). |
| Musical state | Partially implemented | Dynamic MIDI tracks, nested clips and notes, global constant tempo, scoped persistent entity IDs. Tempo/meter maps and independent clip sources remain planned. |
| API | Partially implemented | Typed C++ command/session interface, batch parse and JSON discovery for thirteen commands, revisioned snapshot query. No remote transport. |
| Transactions and undo | Implemented for the slice | Preview, stale-base rejection, atomic commit and in-memory undo/redo. Persistent revisions, diff and variants are specified. |
| Project storage | Implemented for format 1 | UTF-8 bounded project records, staged replacement and reopen. Asset store, crash durability and host file coordination are specified. |
| Audio | Reference playback and export implemented | Windows output via JUCE and bounded polyphonic MIDI playback. Independent offline PCM16 mono export. Plugin graphs and production instruments remain specified. |
| Desktop | Windows MIDI workspace implemented | Arrangement and piano roll use shared edits, snapshots and typed IDs. Project lifecycle, themes, on-demand properties, click-to-draw notes, piano audition, velocity and output settings are functional. See [Windows desktop verification](../verification/windows-desktop.md) for checked behavior and open acceptance. |
| Agent integration | Specified | MCP, script isolation, capability tokens, extension SDK and real-agent acceptance remain unimplemented. |

[Requirements and check mapping](../specifications/README.md) · [Milestones](../roadmap/README.md)
