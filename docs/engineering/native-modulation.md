# Native Modulation

`kj.modulation` (schema 1) is the native chorus/flanger effect of MIX-015 ([#334](https://github.com/gabrielezed/kj-daw/issues/334)).
It uses the shared moving delay line in `providers/native/dsp/modulated_delay.hpp` (written by #333 and copied
unchanged). Code: `providers/native/modulation/modulation.cpp`, with 11 published parameters.

## Signal path

```text
input -> ModulatedDelay L/R (cubic moving read) -> Low Cut high-pass -> Mix -> output
            ^ feedback * bounded(wet)
            + several voices or one moving tap
```

- **Chorus** (default): 1 to 8 voices. Voice `v` has a static spread factor `0.75 + 0.5 v/(voices-1)` around Base
  Delay and LFO phase offset `v/voices`. The wet sum is divided by `sqrt(voices)` so the level stays about the same
  with every voice count; the feedback path keeps the earlier `1/voices` average so its loop gain stays below one.
  The right channel adds Stereo Phase (-180 to +180 degrees) to the LFO phase.
- **Flanger**: one moving tap around Base Delay with ±180 degrees of stereo phase and Feedback from -95 % to
  +95 %. Positive feedback adds the comb peak at multiples of `1 / delay`, negative feedback flips it; at Depth 0
  and integer delay frames the wet path is exactly `z^-D / (1 - feedback z^-D)`.
- **Movement**: Rate runs from 0.02 to 10 Hz, or Sync chooses a note value from 1/32 to 1/2. Depth (0 to 20 ms)
  scales the sine or triangle LFO. At Depth 0 the delay stays at Base Delay (0.1 to 40 ms).
- **Tone and mix**: Low Cut (20 to 2000 Hz, 12 dB per octave) is a high-pass on the wet signal and is bypassed
  at 20 Hz. Mix crossfades from dry to wet.

## Determinism and real-time behaviour

- The delay ring is allocated in `activate()`. `process()` allocates and locks nothing.
- Free Rate advances its LFO phase once per sample, so different block sizes give identical output.
- Synced phase comes from the project clock: a sync note value is one cycle long from the song grid. A render
  from frame 0 and a seek to any whole cycle at the same tempo produce identical phase and output. A
  quarter-note cycle at 120 BPM is 24,000 frames at 48 kHz.
- Continuous controls smooth over 5 ms. Mode, Voices, LFO Shape and Sync changes crossfade the old and new wet
  paths over 20 ms, so moving them while playing does not click. A running fade keeps its two sides fixed and
  finishes before a newer change starts the next fade. Turning Voices through 1 to 8 while playing keeps the
  largest sample step near the 0.013 of the test tone (worst 0.019) instead of jumping (0.36 before). Modes,
  Shape and Sync use the same rule (worst 0.014, 0.014 and 0.006).
- On white noise with Mix 100 %, the wet level measured -0.9 dB at 1 voice, -5.6 dB at 3 and -9.8 dB at 8 with
  the old average. With the square-root compensation the relative level is 0.00 dB at 1, +0.01 dB at 3 and 0.00 dB
  at 8 (48 kHz, 2 s test noise).
- Feedback is limited to ±95 %. A soft bound above ±1.5 keeps maximum-feedback settings finite while leaving
  normal-level comb response linear. Both modes, both shapes and all voice counts stay finite at ±95 %.

## Interpolation measurements

`tests/unit/modulation.cpp` compares both interpolations of the shared delay line with the ideal band-limited
sine at 10 kHz, 48 kHz, at a half-frame tap and with a 3 Hz, ±2-frame moving tap. Measured in the Debug test run:

| Interpolation | Treble loss at 0.5 frame | Error vs ideal, fixed | Error vs ideal, moving |
| --- | --- | --- | --- |
| Linear | -2.01 dB | -13.70 dB | -15.87 dB |
| Catmull-Rom cubic | -0.53 dB | -24.49 dB | -26.19 dB |

The effect uses cubic interpolation, so treble loss at this extreme is about half a decibel and the moving error
is 10 dB lower than linear.

## Panel and evidence

The panel in `providers/native/modulation/panel/` has an animated movement display with two LFO cycles and the
moving delay positions for both channels, plus knobs and menus in the sampler panel style in both themes.
`tests/desktop/EffectVerification.cpp` checks every control, knob preview, undo refresh and both captures
(`modulation-light.png`, `modulation-dark.png`).

`tests/unit/modulation.cpp` covers the hand-computed zero-depth comb response, synced render/seek phase parity,
chorus voices and stereo phase, bounded maximum feedback, click-free parameter moves, block-size independence,
zero callback allocations, interpolation loss and distortion, discovery, automation, undo and persistence.
