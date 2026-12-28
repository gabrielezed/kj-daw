# Wave Synth

The application composition root registers `kj.wave-synth` at provider schema 1 ([specification](../specifications/18-wave-synth.md)). Wave Synth is a general-purpose polyphonic wavetable synthesizer implemented as a stereo `RetainedProcessor` ([ADR-021](../decisions/0021-retained-processors.md)). It depends only on `kj_device_contracts` and exposes 111 descriptor-backed parameters across oscillators, phase modulation, sub, noise, multimode filter, envelopes, LFOs, an 8-slot modulation matrix and voice settings.

## Signal path and DSP

Each voice renders in order **Osc 3 → Osc 2 → Osc 1** so modulators precede their carriers:

- **Oscillators (`osc1`–`osc3`)**: 24-level band-limited wavetables (two levels per octave from 20 Hz, 4,096 / 2,048 / 1,024 samples plus guard sample) with linear interpolation and a shared normalization gain across levels. Shapes: `Sine`, `Triangle`, `Saw`, `Pulse` (difference of two saw reads offset by `oscN-width`, zero DC) and `User` (1–8 custom waves stored as 256 signed 16-bit points or 128 harmonics with amplitude and phase in the versioned opaque state; an empty state keeps built-in Sine and Saw; `oscN-position` morphs smoothly across all active user waves). Unison supports 1–8 copies spaced evenly in `[−detune/2, +detune/2]` and stereo spread, scaled by `1 / sqrt(count)`. Pan 0 gives `1 / sqrt(2)` per side.
- **Phase modulation (`pm-3-2`, `pm-3-1`, `pm-2-1`)**: takes the modulator's normalized mono unison sum before its level, so a level-zero modulator still modulates its carrier. Depth is quadratic up to 2 cycles peak (`2 × (percent / 100)²`). Table level selection widens bandwidth by `f_carrier + 2π × index × f_modulator`.
- **Sub and noise**: mono, centered (`1 / sqrt(2)` per side). Sub plays Sine or Square at `−1` or `−2` octaves and can bypass drive and filter (`sub-direct`). Noise uses a deterministic `(start_frame, pitch)`-seeded generator with a one-pole low-pass tone (`noise-color`).
- **Drive and filter**: Padé waveshaper `x(27 + x²) / (27 + 9x²)` clamped to ±3 (0–24 dB, bypassed at 0 dB) into a trapezoidal SVF (`Off`, `Low 12`, `Low 24`, `Band 12` with unity peak gain, `High 12`, `Notch`). Cutoff is capped at 45 % of the sample rate; resonance maps logarithmically to Q 0.5–20 without self-oscillation. Key tracking around C4 and `filter-envelope` (Env 2) add in semitones.
- **Envelopes and LFOs**: three closed-form exponential ADSR envelopes (`amp`, `env2`, `env3`, 16-frame minimum segment, release from current value to exact zero; zero sustain ends the voice after decay). `amp-velocity` scales amplitude by `1 − s + s × velocity / 127`. Two LFOs (`lfo1`, `lfo2`) with 6 shapes (`Sine`, `Triangle`, `Ramp up`, `Ramp down`, `Square`, `Random`), free rate (0.01–40 Hz) or 18 tempo divisions (`4 bars` to `1/32T`), per-note fade-in or shared phase anchored to frame/tick.
- **Modulation matrix (`mod1`–`mod8`)**: sources `Off`, `Env 2`, `Env 3`, `LFO 1`, `LFO 2`, `Velocity` (0..1), `Key` (`(pitch − 60) / 60`), `Random` (−1..1), `Mod Wheel` (CC 1, 0..1) and `Pressure` (0..1); 20 targets covering pitch, oscillator levels/shapes, detune, PM depths, cutoff (±60 st), resonance, pan, amplitude and LFO rates (±4 octaves). Multiple slots targeting the same destination sum and clamp to the target range.
- **MIDI controls**: pitch bend moves every sounding voice directly by `bend-range` (0–48 st, default 2). Sustain pedal (CC 64, down from 64 up) defers note-offs until pedal rise, releases a waiting voice on same-pitch re-strike, and never lets a waiting key reclaim pitch from a held key in Mono/Legato. Volume (CC 7) and expression (CC 11) each scale output level by `(value / 127)²`. Every continuous controller ramps smoothly over 64 frames (4 ticks) in a split-invariant way; `reset()` returns all controls to rest.
- **Voice modes**: `Poly` (1–32 voices + 8 spare 64-frame stealing fade slots), `Mono` (last-note priority, retrigger from current envelope value, glide on every note) and `Legato` (overlapping notes glide without restarting envelopes or phase). Output `level` spans −60 dB (exact silence) to +12 dB.

## Phase modulation aliasing

Measured at 48 kHz with a 440 Hz 1:1 sine carrier and sine modulator (`osc2-level = 0%`, 4,096-point 4-term Blackman-Harris spectrum up to 20 kHz):

| `pm-2-1` | Peak phase deviation | Worst non-harmonic component (< 20 kHz) |
| --- | --- | --- |
| 25 % | 0.125 cycles | −91.4 dB |
| 50 % | 0.500 cycles | −91.5 dB |
| 75 % | 1.125 cycles | −91.6 dB |
| 100 % | 2.000 cycles | −91.5 dB |

High carrier/modulator frequencies with non-sinusoidal waveforms and high PM index can still fold above Nyquist; oversampling is not part of version 1.

## Programmatic workflow

Assign the instrument with `devices.assign-instrument TRACK "kj.wave-synth"` and configure any subset of its 111 parameters with `devices.set-parameter` in physical units (Hz, ms, st, ct, %, dB, deg; percentage levels convert internally as `(percent / 100)²`). Edit custom user waves via `devices.invoke` (`wave-set-points`, `wave-set-harmonics`, `wave-set-phases`, `wave-copy`, `wave-set-count`, `load-patch`) and inspect them via `devices.query` / `kj-headless device-query` (`wave-points`, `wave-harmonics`). Table building removes DC, normalizes peak amplitude, turns silent or constant waves into exact silence, and runs in `prepare()` only. Discovery (`discover-routing` / `kj_discover_operations`) publishes every parameter's description, group, choices, `activeWhen` conditions, `automatable` status, `scale` and provider operations. Wave Synth declares `written_pitch` conservatively ([ADR-110](../decisions/0110-fit-rhythm-and-candidates.md)) so sample fit reads its written notes whenever its settings do not transpose, strongly PM-modulate, pitch-modulate, glide or drop the fundamental. Preview, commit, candidate render, undo/redo and save/reopen work identically to other native instruments.

See `tests/fixtures/wave-synth-showcase.kj` for a four-track arrangement (Bass, Pad, Pluck and Lead) built entirely through public operations.

## Factory patches

`devices.invoke TRACK "load-patch" "patch=i:N"` replaces all parameters and waves in one undo step. In the desktop, the **Load Patch** menu beside the instrument name does the same and shows the name of the patch until it is edited. Automation lanes of the track stay and keep driving their parameters. The names are the choices of the operation in discovery. Each stays within 1 LU of the target of its role ([factory levels](factory-levels.md)), and six notes at velocity 100 stay below −3 dBTP.

| N | Bass | N | Lead | N | Pad | N | Keys and plucks |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 0 | Round Bass | 4 | Silk Lead | 8 | Warm Pad | 12 | Soft Keys |
| 1 | Wide Bass | 5 | Bright Lead | 9 | Drift Pad | 13 | Drawbar Keys |
| 2 | Rubber Bass | 6 | Reed Lead | 10 | Breath Pad | 14 | Short Pluck |
| 3 | Talking Bass | 7 | Wire Lead | 11 | Glass Pad | 15 | Wooden Bars |

The mod wheel changes the character of every patch. Basses and all leads but Bright Lead are Mono or Legato.

## Editing and automation during playback

- Note and parameter edits do not stop other sounding notes. A knob is heard while it moves and makes one commit on release ([ADR-065](../decisions/0065-instruments-edited-in-place.md)). `amp-release`, edited waves and a loaded patch with other waves start a new instance, which ends the sounding notes.
- Lanes drive every continuous parameter except the releases, with one point every 32 frames, so the result does not depend on the audio block ([ADR-066](../decisions/0066-instrument-automation-points.md)).

## Desktop panel

The instrument window shows a [dedicated panel](../decisions/0068-dedicated-device-panels.md) with every parameter. Its source is `providers/native/wave_synth/panel/`.

- The screens show the waveform, the routes of the phase modulation, the filter response, the envelopes and the LFOs. They follow a knob while it moves.
- The outer yellow arc of a knob is the range that the matrix can move it to; for the cutoff it includes the **Env 2** knob. Aftertouch and mod wheel count at full travel.
- A control without effect is dimmed and keeps its value.
- **DRAW** appears on an oscillator with the User wave and opens the eight user waves, which all oscillators share. Draw with the mouse, or choose a place with the left and right arrows and move it with up and down (Shift for small steps). **HARMONICS** shows the same wave as 128 levels. One stroke is one undo step.

## CPU cost

`kj-wave-synth-bench` in GCC 13 release builds on one core of a shared cloud Xeon, 48 kHz, 256 frames, December 24, 2026. The budget is the one of [section 12.1](../specifications/18-wave-synth.md#121-cpu-budgets), scaled by the Poly Synth reference of the same run (0.245 %).

| Fixture | Before | After | Budget |
| --- | --- | --- | --- |
| B1: 1 note, 1 saw | 0.067 % | 0.050 % | 0.107 % |
| B2: 16 notes, 2 × 4 | 1.97 % | 1.19 % | 1.28 % |
| B3: 16 notes, 3 × 8, 8 routes | 4.08 % | 2.34 % | 3.20 % |
| B4: B3 with 32 notes | 8.14 % | 4.65 % | 6.39 % |
| B5: B3 with phase modulation | 4.51 % | 2.70 % | 4.26 % |
| B6: B3 releasing | 1.61 % | 0.93 % | Below B3 |

The MSVC release build in CI also meets every budget. On its slower runner, where Poly Synth costs 0.574 %, B2 costs 1.91 % (budget 2.99 %), B3 3.80 % (7.49 %), B4 7.57 % (14.97 %) and B5 4.13 % (9.98 %). Each run of the Windows package job prints the table.

The gains come from SSE2 oscillators and drive, filters that run two stereo voices at once, and control values that are kept while their inputs stay the same. None of them changes a sample: `tests/unit/wave_synth_kernels.cpp` compares each kernel with the scalar reference bit by bit, and the renders of the showcase and of all 16 patches are byte-identical before and after. Voices of a fully mono patch still filter one by one. The `wave-synth-cost` test fails when B3 costs over 12.5 times the Poly Synth reference (9.7 when written).
