# Distortion

`kj.distortion` (schema 3) is the native distortion of MIX-008 ([#192](https://github.com/gabrielezed/kj-daw/issues/192)). Its one job is to add harmonics, from warmth to fuzz and metal. It has no EQ bands: the EQ before and after it does that, as the issue lists. Code: `providers/native/distortion/`, with filters from `providers/native/dsp/`. Discovery publishes the 17 parameters.

## Signal path

```text
input -> upsample -+-> minus lows -> focus -> drive -> style -> 1/focus -> no constant part -> tone -> level -+-> mix -> downsample -> treble -> output
                   |-> lows x clean-lows, averaged ---------------------------------------------------------+
                   +-> input, averaged ---------------------------------------------------------------------+
```

- `low = input - high-pass(input)`, 12 dB per octave, so both parts always add up to the input.
- `focus` is a first-order tilt around 1 kHz, up to 12 dB at each end, and its exact inverse after the style.
- The constant part is everything under 2.5 Hz, taken out by a fourth-order low-pass and a subtraction. A plain high-pass would turn the phase of the bass and cancel part of it beside the clean sound.
- At the ends of their ranges `low-split` and `tone` fade out, so a lane can pass through "off" without a step.
- Mid and Side distort one part and leave the other as it was, with only a delay.

Settings change every 16 frames with a 5 ms glide. A style change runs both styles for 20 ms and blends them. A target change fades the effect out and in.

## Antialiasing

Every curve is replaced by its mean between two samples (first-order antiderivative antialiasing), at 2, 4 or 8 times the rate. Each mean delays by half a sample and dulls the treble a little. Therefore every path, clean or distorted, passes exactly four means: one per curve, the rest added. All styles and the clean sound stay in phase, and one short filter at the end restores the treble. `ln cosh` and `tanh` come from one table of cubic pieces, so the integral and the curve agree.

Latency is 56, 61 or 63 frames at 2x, 4x and 8x, at any sample rate. Only `oversampling` changes it.

## Styles

The curve is `f(x) = (1 - h) tanh(x) + h clamp(x, -1, 1)` with `h` from `hardness`. `bias` moves it by up to 1.5: `f(x + b) - f(b)`.

| Style | Structure |
| --- | --- |
| Clip | One curve |
| Tube | Two curves with 60 and 40 % of the drive in decibels, a low cut at 15 Hz and a high cut at 10 kHz between them. The first leans with the level, 2 ms up and 60 ms down |
| Overdrive | The input plus a curve fed above 720 Hz, then a high cut at 5 kHz |
| Fuzz | Two curves with 35 and 25 dB at full drive, fed between 55 Hz and 1.8 kHz, then 95 Hz and 1.2 kHz |
| High Gain | Three curves with a third of the drive each, 100 Hz to 8 kHz between them, and small fixed offsets |
| Octave | Rectifier, low cut at 40 Hz, one curve |
| Fold | A triangle folder. `hardness` has no effect |

The filters inside the styles are first order. The high cut in Tube is an addition to the issue: without it, the second curve met harmonics far above the audible range and aliased 11 dB more at 4x.

## Automatic level

At the first use of the device a table measures how loud each style makes pink noise at -18 dBFS RMS, over drive, hardness and bias. It takes about 0.2 s on the preparing thread and is shared by every instance. `auto-level` divides by that value, so it follows settings and never the sound.

The correction raises by 6 dB at most. A strong bias gates the quiet reference almost away, but a loud hit still reaches full scale, and a larger boost would be dangerous. So gated settings stay quieter than the reference.

## React

The key is the external one of the insert, or the input. Its peak over 10 ms, the louder of both channels, is compared with `react-threshold`. The amount reaches its full value 12 dB above it, and the drive waits for the sound on its way through the upsampling, so key and input meet at the same frame.

Readings: `input`, `key`, `drive` (in use), `output`. Listening controls: `listen` (Output, Difference, Key) and `equal-loudness`. The query `static-curve` returns the output for a positive and a negative input at a level, without the filters.

The panel in `providers/native/distortion/panel/` draws the curve with the part that the sound uses, one cycle of a sine before and after, and the drive in use beside the fader ([ADR-068](../decisions/0068-dedicated-device-panels.md)).

## Older projects

Schemas 1 and 2 open with `drive`, `tone` and `output` unchanged, also in automation. Soft Clip becomes Clip with `hardness` 0, Hard Clip becomes Clip with 100, and Fold stays Fold. Automatic level is off. They may sound slightly different, because `tone` now falls by 12 dB per octave.

## Evidence

`tests/unit/distortion.cpp` covers the acceptance list of the issue. Measured by hand on December 24, 2026, x86-64 GCC `-O3`, a shared Xeon at 2.3 GHz, 48 kHz:

| Check | Goal of #192 | Result |
| --- | --- | --- |
| Aliasing, 4,999 Hz at -6 dBFS, hard Clip, 48 dB | -45 dB at 4x, -58 dB at 8x | -49.6 and -62.1 dB |
| Same tone, High Gain, 60 dB | -55 dB at 4x | -60.2 dB |
| Worst of 12 tones from 1 to 12 kHz, hard Clip, 48 dB | recorded | -44.8 dB at 4x, -57.0 dB at 8x, both at 12 kHz |
| Fold, 24 dB | recorded | -37 dB at 4x, -66 dB at 8x |
| Clean lows, focus and mix against the plain path | -100 dB | below -100 dB |
| Automatic level on pink noise, every style, 0 to 60 dB of drive | 1 dB | within 0.8 dB at the default hardness and bias, 0.9 dB at 85 % and 40 % |
| CPU of one core, stereo, Clip at 4x | 1.5 % | 1.1 to 1.7 % from run to run |
| CPU of one core, stereo, High Gain at 8x | 4 % | 4.3 to 5.7 % from run to run: missed |

With `low-split`, `focus`, `tone` and `react` all in use, High Gain at 8x takes about 6 %. Processing both channels in one vector is the obvious next step.

Listening by the owner and a comparison with commercial distortions are open. The metal test needs the EQ of #174.
