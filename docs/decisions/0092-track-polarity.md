# ADR-092 | Track polarity

Status: proposed, implemented for MIX-010 (#231).

**Context.** A microphone wired or placed with the opposite polarity thins out the sound when it is summed with the others. KJ had no way to turn it around.

**Decision.**

- **A switch on each track**, `tracks.set-polarity`, stored as `inverted` in the track mix. It multiplies the signal by -1. Preview, undo, comparison, combination and descriptions treat it like mute.
- **Before the effects.** Compressors, sidechain keys taken before the fader, sends and files written before the effects all hear the corrected signal. On a parent it turns over the sum of its children ([ADR-091](0091-a-parent-track-carries-its-children.md)).
- **No click.** A change while playing crosses zero in the 5 ms that the fader uses.
- **Format 27** appends `1` to the `track` record of an inverted track. Other tracks are written as before.

**Alternatives.** A switch on each audio item would let takes of one track disagree, and an effect would take a slot and could be placed after a compressor. Groups have no switch, because their tracks do. Inverting one side of a stereo recording is a different tool and stays out.

**Consequences.** An earlier KJ refuses format 27. The switch turns the whole signal over and does not move it in time: a microphone that is only farther away needs a shift of its item.

**Evidence.** `tests/unit/polarity.cpp` sums the same recording with one track inverted and finds silence, also through sends, a parent and an effect on the bus. `tests/integration/headless.cmake` migrates `lantern-crossing-v26.kj` with identical audio. The desktop verification clicks the lamp of the mixer strip.
