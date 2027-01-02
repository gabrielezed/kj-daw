# Native Delay

`kj.delay` (schema 3) is the extended native delay of MIX-014 ([#333](https://github.com/gabrielezed/kj-daw/issues/333)).
It builds on the original delay from #39 and note sync from #117. Code: `providers/native/mix/delay.cpp`, with the
shared moving read line in `providers/native/dsp/modulated_delay.hpp` (also used unchanged by #334). Discovery
publishes 16 parameters.

## Signal path

```text
input -> delay line L/R (moving read, cubic) -> width/ping-pong -> ducking -> mix -> output
          ^ feedback * tone * saturation <--------------------------------+
```

- **Time.** Time and Sync set the left delay. With Link on, the right follows it; with Link off, Right Time and
  Right Sync are independent. Free time runs from 1 to 4001 ms and is rounded to whole frames whenever Mod Depth
  is zero, so static repeats do not lose treble in interpolation and match the old effect when another control
  moves. Sync keeps the #117 note values and the two-second line limit (longer values halve until they fit).
  Synced delay follows the project clock through tempo changes.
- **Stereo.** Link, Right Time, Right Sync, Ping-Pong and Width (0 to 200 %). Ping-Pong feeds the input to the
  left line, crosses feedback to the right and back, so repeats alternate sides. Width at 100 % keeps the two
  channels, at 0 % makes the wet repeats mono and at 200 % widens the side component.
- **Tone.** Low Cut (20 to 2000 Hz) and High Cut (500 to 20000 Hz) are 12 dB per octave filters in the feedback
  path. The first repeat is the uncoloured delayed input; later repeats get thinner or darker. At 20 Hz and
  20 kHz they are bypassed.
- **Modulation.** Mod Rate (0.05 to 10 Hz) and Mod Depth (0 to 20 ms) move the read position. Left and right use
  a quarter-cycle offset. Its cubic tap avoids the treble loss and aliasing of a linear moving tap.
- **Character and ducking.** Saturation (0 to 100 %) is a soft `tanh` curve in the feedback path. Feedback runs
  from 0 to 95 %, below oscillation. Ducking (0 to 100 %) lowers the wet repeats by up to 24 dB while the dry
  input envelope plays, with fast attack and slower release.

Feedback is bounded at 95 % for every filter and saturation setting; the feedback path stays finite and below
oscillation. Parameter changes smooth over 5 ms.

## Time changes

Changing Time, Sync, Link, Right time or either sync value must not click. **Time Mode** chooses:

- **Crossfade** (default): for a jump the old and new taps blend linearly over 30 ms. A running fade keeps its
  target fixed and finishes before a newer target starts the next fade. Slow movement follows directly without
  pitch shift.
- **Glide**: the read position slews toward the target at no more than half a sample per sample, bending pitch
  like tape.

A continuous 250 to 450 ms Time drag over half a second on a 200 Hz sine at 0.5 had a largest sample step of 0.32
before this rule and now measures 0.023 (normal slew 0.013); a 32-frame Time automation ramp measures 0.023.
Tempo changes in Sync continue to warp the read position as before, so repeats stay on the grid without a jump.
Seeking calls `clear()`, which empties the lines and resets the transition and modulation phase; block splits and
renders give the same result.

## Older projects

Schemas 1 and 2 open as schema 3 with their stored mix, feedback, time and sync values. New controls take their
neutral defaults (Link on, Width 100 %, Low Cut 20 Hz, High Cut 20 kHz, Mod Depth 0 ms, Saturation 0 %, Ducking
0 %), and Right Time is initialised from the old Time. While these controls and Time/Sync stay at their starting
values, the processor runs the earlier algorithm verbatim, so static old projects render sample-identically. An
old project with automated or moved Mix or Feedback switches to the extended engine, smooths the control over
5 ms and still reads whole frames while Mod Depth is zero; at 44.1 kHz with Time 321.3 ms and Feedback 60 % the
old versus new error falls from 4.7 dB below the signal (16.6 dB at 251 ms) to 0 after the smoothing in the tests.
The test `tests/unit/delay.cpp` compares the new processor with an independent copy of the old algorithm for free,
synced and tempo-changing cases, fractional 44.1 kHz times with automated Mix or Feedback, and several block sizes.

## Panel and evidence

The panel in `providers/native/mix/panel/` shows the repeat timeline with decay, tone and stereo cues, plus knobs,
LED lamps and menus in the sampler panel style in both themes. `tests/desktop/EffectVerification.cpp` checks every
control, knob preview, undo refresh and both captures (`delay-light.png`, `delay-dark.png`).

`tests/unit/delay.cpp` covers schema migration, sample-identical legacy renders, fractional 44.1 kHz times with
automated Mix/Feedback, frame-exact free/synced/unlinked repeats, ping-pong and width, tone and saturation,
bounded maximum feedback, block-size independence, zero callback allocations, click-free Time/Sync/mode changes,
continuous Time drag and automation ramps, discovery, automation, undo and persistence.
