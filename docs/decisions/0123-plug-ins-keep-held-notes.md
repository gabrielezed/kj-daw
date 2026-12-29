# ADR-123 | Plug-ins keep their held notes

Status: implemented for HISTORY-006. Extends [ADR-065](0065-instruments-edited-in-place.md) and [ADR-122](0122-a-version-takes-over-while-it-plays.md) to VST3 instruments.

**Context.** A VST3 instrument already moved to the next schedule without a restart, but its held notes ended there. Adding a note at bar 20 cut the pad of a plug-in at bar 2, and one plug-in anywhere in the song turned off the changeover of ADR-122 for every track.

**Decision.**

- **Held notes go on.** `InstrumentProvider::keeps_notes` promises that notes do not depend on `ProcessorEvent::occurrence`. The VST3 processor pairs notes by pitch, so it sets it. The lane then carries held notes as ADR-065 does for instruments edited in place. This covers every edit and every version with the same tempo and meter map, at once and without a second copy of the plug-in.
- **Another tempo needs a second copy.** Then the worker of ADR-122 starts the plug-ins of the new version and catches up. Each lane remembers how long its device took to start. When the plug-ins that would otherwise keep running took more than two seconds together, KJ uses the plain handoff: the version is heard at once and held notes of retained instruments end.
- **Limits of the catch-up.** Effect tails are followed for two seconds at most when a plug-in is present, because many report an endless tail. A block may take half a second. After a quarter of a second of work KJ compares the pace with the playhead and gives up when three seconds would not be enough. A missed block, a failed start or too many devices also lead to the plain handoff.

**Consequences.** A plug-in that was replaced, or a change of the plug-in delay at the same tempo, still leaves held notes of retained instruments silent until the next note when a plug-in is present. A second copy doubles the memory of the plug-ins for a moment, and KJ does not measure it. `--verify-vst3` measures start, silence and callbacks with the test plug-in in real time. The mode for a chosen plug-in reports the same numbers. On the Windows CI machine a Debug build started the test plug-in in 3.7 seconds. An edit and a version with the same tempo left no silence. Commercial plug-ins are NOT RUN.

**Alternatives.** Always starting a second copy would delay every switch by the start of all plug-ins. Sending the held notes again after a restart would repeat their attack.
