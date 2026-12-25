# ADR-089 | Notes that play an effect

Status: proposed, implemented for MIX-009 ([#209](https://github.com/gabrielezed/kj-daw/issues/209)). Extends [ADR-029](0029-processor-effects.md) and [ADR-055](0055-sidechain-keys.md).

**Context.** An envelope that notes start is common in electronic music: a muted track with a rhythm opens a pad or a bass. Effects could follow the sound of another channel, but no effect received notes.

**Decision.**

- An insert gains a notes source, a track. Zero means the track that holds the insert. `inserts.set-notes channel slot source` sets it, for providers that declare `note_input`. On a group and the master, zero gives no notes.
- The notes come from the arrangement, clips and patterns, and not from the instrument. So mute, solo and a missing instrument do not matter, and routing cannot form a loop.
- Events carry the frame where the effect hears the arrangement. Latency before it in the chain is included, as for automation.
- When an effect starts in the middle, after a jump or after an edit of the notes, the first block sets `ProcessorContext::history`. Its events then begin with the recent past, each with its `age` in frames: at least 64 events when there are as many, and up to 64 notes held from before. They replace every note that the device knew. An envelope can so be exactly where it would have been, also in the release of a note that has ended.
- A block carries at most 384 note events for an effect. A denser arrangement is refused when it is prepared, like that of an instrument.
- Removing the source track returns the effect to its own track, in the same undo step. The render of one channel keeps the notes of the tracks that play its effects, and those tracks stay silent.
- Project format 25 appends the source to `insert` records that have one.

**Alternatives.** Hearing the instrument through the sidechain needs a sound for each trigger, finds its start late and loses pitch and velocity. Playing the past at high speed before a start costs time on the audio thread.

**Consequences.** The feed depends on the project and is prepared with the playback plan. An earlier KJ refuses format 25. Live input from a keyboard does not reach effects.

**Reconsider** when hosted effects should receive MIDI, or when an effect needs pitch bend and controllers.

**Evidence.** `tests/unit/effect_notes.cpp` and `tests/unit/envelope.cpp`.
