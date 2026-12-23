# ADR-058 | Instrument automation and MIDI controls

Status: accepted. On December 23, 2026 the owner asked for instrument parameters, pitch bend and MIDI controllers together ([#80](https://github.com/gabrielezed/kj-daw/issues/80)).

**Context.** Automation reached levels, pan and effects but no instrument parameter. A source held notes only, so a MIDI file lost its bends, pedal and expression, and a plug-in never received a controller.

**Decision.**

- A MIDI source holds one lane per control: `pitch-bend` (-8192 to 8191), `pressure` and `cc0` to `cc119` (0 to 127). Points are in source ticks and take the curves of automation lanes. The first and last values hold to the ends of the source. A lane belongs to the source, so every placement plays it and no other source hears it.
- `sources.set-control` replaces a lane and `sources.replace-control-range` a part of it. Splitting a clip divides its lanes at the interpolated value, and shortening a source cuts them.
- A track automates its instrument with the lane `instrument:PARAMETER` at slot 0, through the `automation.*` operations. Assigning another instrument, or none, removes these lanes in the same undo step.
- Instruments that prepare notes ahead (Sampler, Poly Synth) declare how each parameter responds. Pitch and level parameters move while a note sounds. The others, such as an envelope time or a sample start, are read when a note starts. Discovery reports this as `follows`.
- Pitch bend, volume (CC 7), expression (CC 11) and the pitch and level lanes become one immutable table of playback speed and gain per track or placement, made before playback with a cell every 128 frames. A note integrates the speed, so it can start or seek anywhere with bounded work and gives the same samples. The sustain pedal (CC 64) lengthens notes while the schedule is prepared. The new `bend-range` parameter sets how far a full bend moves, 2 semitones by default. These instruments ignore the other controllers.
- Running instruments (VST3) receive controls as timed events, at most one per control every 128 frames, and automation as parameter changes. After a start, a seek or a new schedule they first receive the value of each control. A control returns to rest when the next source does not use it.
- MIDI file import keeps controllers, bends and channel pressure. Events at most a 1/64 note apart become a line, others a step; switches such as the pedal always step. Export writes glides in steps of 10 ticks and returns controls to rest where a source ends.
- Project format 22 adds `control` records with `point` lines to sources.

**Alternatives.** Controls as single events with IDs would match a MIDI file byte for byte but would make a drawn bend thousands of entities and would need a second editor. Lanes on the track would not follow a repeated pattern. Rendering the instruments sample by sample as running voices would let every parameter move, but notes could no longer start anywhere without replaying the song.

**Consequences.** Envelope and filter-like settings do not change inside a held note of the Sampler and Poly Synth. Two overlapping placements on one track share a plug-in's controls, and the later event wins. Preview keys ignore lanes. Channel mode messages, key pressure and program changes are still reported as dropped on import.

**Reconsider** with live MIDI input and recording (MIDI-IO-001), with per-note expression (MPE), or when Wave Synth needs controllers as modulation sources.
