# Current implementation

| Area | Status | Evidence or boundary |
| --- | --- | --- |
| C++20 build | Implemented | Seven static module targets and desktop-independent CLI. Windows validation is recorded in [verification](../verification/README.md). |
| Musical state | Partially implemented | Dynamic MIDI tracks, nested clips and notes, global constant tempo, scoped persistent entity IDs. Tempo/meter maps and independent clip sources remain planned. |
| API | Partially implemented | Typed C++ command/session interface, batch parse and JSON discovery for ten commands, revisioned snapshot query. No remote transport. |
| Transactions and undo | Implemented for the slice | Preview, stale-base rejection, atomic commit and in-memory undo/redo. Persistent revisions, diff and variants are specified. |
| Project storage | Implemented for format 1 | UTF-8 bounded project records, staged replacement and reopen. Asset store, crash durability and host file coordination are specified. Old prototype projects use the archived tool. |
| Audio | Implemented offline | Independent PCM16 mono reference renderer for MIDI timing. Devices, plugin graphs, real-time scheduling and production instruments are specified. |
| Desktop | Specified | KJ uses AGPL-3.0-only, compatible with the selected JUCE 8 open-source option. Exact modules, toolchain and platform integration still need validation. No desktop target or visual verification. |
| Agent integration | Specified | MCP, script isolation, capability tokens, extension SDK and real-agent acceptance remain unimplemented. |

[Requirements and check mapping](../specifications/README.md) · [Milestones](../roadmap/README.md)
