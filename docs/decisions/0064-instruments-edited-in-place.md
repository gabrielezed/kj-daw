# ADR-064 | Instruments edited in place

Status: proposed, implemented for INST-003 (H3, H5, H6). Owner listening is open.

**Context.** Every commit during playback replaced the schedule, and the new schedule reset each retained instrument. Adding a note at bar 20 cut the pad that was sounding at bar 2, and a cutoff change started a new instance. [ADR-049](0049-vst3-process-isolation.md) already lets isolated devices move to the next schedule, but it still resets them. Prepared-note instruments have no such cut, because a note is a function of its frame.

**Decision.**

- **Opt in per provider.** `InstrumentProvider::in_place_changes` promises that `deliver()` is safe from any thread while `process()` runs, and that notes do not depend on `ProcessorEvent::occurrence`. Wave Synth sets it. Every other instrument keeps its behavior.
- **Parameter commits go to the running instance.** `DeviceHosting` keeps the values that the instance holds. A commit, undo or redo sends the differences through `deliver()` and reuses the schedule. A parameter that `deliver()` refuses, such as `amp-release`, or a change of the opaque state builds a new instance. A parameter with an automation lane is not sent, because the lane decides its value.
- **A preview is the same path without a revision.** The knob of the generic editor sends each value while it moves and makes one commit on release. Escape, a closed window or a rejected commit send the saved value back. Nothing restarts.
- **A schedule can continue the one before it.** When tempo map, meters, output rate, pattern and loop length are unchanged and an in-place instance moves over, the transport keeps its frame, does not reset that instance and does not touch the cursor. A block that is being rendered at that moment stays valid. A seek, stop, loop wrap or tempo edit still resets.
- **Held notes carry over.** The lane numbers the notes it starts. When the schedule changes, a held note continues if the new schedule has a note with the same start frame and pitch that has not ended. Otherwise the instance receives its note-off. A changed velocity does not restart a sounding note. A note inserted under the playhead starts at its next occurrence, as before.
- **Native effects move over too** when their state is unchanged, like isolated ones. Otherwise an edit would cut the reverb of a held note.
- **64 retained instrument tracks** instead of 16. The complete worst case is three graphs of 64 instruments and 64 inserts: the active one, its replacement and an audition. `ProcessorDomain` therefore has 384 slots instead of 128. Isolated VST3 processes keep their own limit of 128.

**Measured.** With 64 Wave Synth tracks and 64 inserts, replacing every instrument at once peaked at 192 of 384 devices. 1,000 random note and parameter edits during playback started no second instance and left no note on.

**Alternatives.** Comparing schedules on the message thread would race with the playhead. Restarting held notes at the edit would repeat their attack. Stable note identities from the project would need a contract change for every provider and still not cover repeated placements. Resetting only edited tracks would still cut the track that a musician is working on.

**Consequences.** Other running retained instruments, including VST3 ones, still end their held notes when the schedule changes. With compensated delay, an edit that adds or removes a sounding channel restarts playback at the same position, as before. The combined limit of 64 simultaneous notes is unchanged.

**Reconsider** when VST3 instruments should continue as well, which needs evidence from real plug-ins.
