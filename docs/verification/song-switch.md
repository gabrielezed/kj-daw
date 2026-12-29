# Song switch while playing

First step of HISTORY-006 ([#280](https://github.com/gabrielezed/kj-daw/issues/280)), December 28, 2026, main at 3452392. The question: what does a musician hear when the song changes to another version during playback, with the transport as it is today?

**Method.** The real `modules/ui/transport/Transport.hpp` in a Linux release build, without an audio device. One thread asked for blocks of 256 frames at 48 kHz in real time. Another offered the new version of the project at 30 Hz, as the desktop does. Each result is compared with the new version played from the same place without a switch. Four pads held notes of two seconds, and the switch fell in the middle of a note. The second project was Glass Amen (13 tracks, sampler, audio items, four effects), switched near second 61.

| New version | Until heard | Silence | What was lost |
| --- | --- | --- | --- |
| Later notes, a removed track, one of four instruments replaced (Wave Synth) | 32 ms | None | Nothing measurable |
| Other notes under the playhead (Wave Synth) | 32 ms | None | The new notes stay silent until the next one starts, 0.95 s here |
| Limiter added to one track (Wave Synth) | 32 ms | 944 ms | **All** held notes, on every track |
| Another tempo (Wave Synth) | 32 ms | 1,127 ms | **All** held notes |
| Poly Synth to Wave Synth on every track | 32 ms | 939 ms | All held notes |
| Limiter added to one track (Poly Synth) | 32 ms | 9 ms | One block and the delay of the limiter |
| Poly Synth, all other cases | One block | None | Nothing, but a step in the waveform up to ten times the usual one, which can click |
| Glass Amen, fewer notes or an EQ on every track | 0 and 32 ms | None | Nothing measurable |

The old version kept playing until the new one was ready. No callback took longer than 0.4 ms of its 5.3 ms.

**Finding.** The change of schedule is not the problem. The gap appears because an instrument that keeps its own state, such as Wave Synth, starts empty and plays nothing until its next note. Poly Synth can compute any moment of a note, so it has no gap. A long pad would stay silent for as long as it was still due to sound.

**Remedy tried.** The new version ran silently from an earlier point, faster than real time, before it was heard:

| Started before the switch | Level of the pads in the first 250 ms | Time to compute, pads | Time to compute, Glass Amen |
| --- | --- | --- | --- |
| 0 to 0.5 s, after the start of the held note | Silent | Up to 0.9 ms | Up to 3 ms |
| 1 s, at the start of the held note | Exact to 0.1 dB | 5 ms | 6 ms |
| 8 s | Exact to 0.1 dB | 36 ms | 54 ms |

**Choice for the next step.** Prepare the new version on the worker as a second schedule. Start it silently at the first note that still sounds at the switch, within a limit, then change over with a short crossfade. The present handoff alone is not enough.

**After the change.** The same method on December 29, 2026 with [ADR-122](../decisions/0122-a-version-takes-over-while-it-plays.md):

| New version | Until heard | Silence | Level in the first 250 ms |
| --- | --- | --- | --- |
| Other notes under the playhead, a removed track, one of four instruments replaced | 131 ms | None | Within 0.1 dB of the new version alone |
| Limiter added to one track, Wave Synth and Poly Synth | 153 and 155 ms | None | Equal |
| Another tempo, Wave Synth and Poly Synth | 115 and 110 ms | None | Within 0.1 dB |
| Every instrument replaced, both ways | 131 ms | None | Within 0.1 dB |
| Glass Amen, fewer notes | 131 ms | None | Equal |

No step in the waveform was larger than the usual ones. The longest callback took 0.38 ms of its 5.3 ms. `--verify-continuity` checks silence, clicks and equality with the version played alone.

**Not run.** VST3 instruments, whose speed ahead of real time and memory for a second instance are unknown. Native memory use. The switch through the desktop, a real audio device and listening. The probe was not added to the repository.
