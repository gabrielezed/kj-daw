# ADR-122 | A version takes over while it plays

Status: implemented on the desktop for HISTORY-006. Follows [ADR-120](0120-song-switch-in-the-open-session.md) and extends the handoff of [ADR-065](0065-instruments-edited-in-place.md).

**Context.** A song switch replaced the schedule like any edit. Instruments that keep their own state start empty, so with another tempo, delay or instrument every held note was silent until the next one, about one second in the [measurement](../verification/song-switch.md). A step in the waveform could also click.

**Decision.** When the musician switches version during playback, the version before keeps sounding and the new one gets devices of its own.

- **A worker catches up.** It runs the new schedule silently, faster than real time, from the first note that still sounds or the longest effect tail, whichever is earlier. At least half a second, at most 30 seconds. It stops an eighth of a second ahead of the playhead.
- **The worker also renders the fade.** The first 20 ms after that place are kept as audio. The audio thread plays the version before, fades to those frames, and goes on with the new schedule in the state that the worker left. It never runs two versions at once, so a switch adds no load to a callback.
- **The place is a tick.** Both versions map it to their own frame, so tempo and plug-in delay can differ.
- **It gives way.** After a seek, a pause, a stop or a late start, and near the end of the song, the version starts like any other schedule. When the message thread comes too late, the worker catches up again with twice the lead, three times at most. Three seconds of work are the limit.
- **Edits wait** until the version has taken over, then follow it.

**Not covered.** A version with a VST3 plug-in uses the handoff as before. A plug-in runs in a process of its own, and the time to start and to catch up is not measured. The same holds for pattern loops and for a switch that changes only the mixer, which needs no new schedule. Other edits keep the handoff of ADR-065. They could use this one later.

**Consequences.** The new version is heard about 130 ms after the switch. During that time both versions hold their devices and delay lines, within the present limits. Tails of the version before end with the fade.

**Alternatives.** Two schedules on the audio thread during the fade would double its load at the worst moment and need a second mixer state. Carrying notes between different devices is not possible in general.
