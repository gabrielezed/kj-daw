# Compressor

`kj.compressor` (schema 3) is the native compressor of MIX-004 ([#172](https://github.com/gabrielezed/kj-daw/issues/172)). Its one job is the level and movement of a whole sound. Pumping in tempo, color, multiband work and complex detector filters come from combining devices, as the issue lists. Code: `providers/native/compressor/compressor.cpp`, with building blocks for the other new effects in `providers/native/dsp/`. Discovery publishes the parameters.

## Signal path

The effect adds only the change: `output = delay(input) * makeup + downsample((gain - 1) * upsample(input))`. A signal without reduction passes bit for bit, also with oversampling, and `mix` adds in phase.

1. The input, or its mid or side part, is upsampled by one, two or four with linear-phase half-band filters.
2. The key is the external one when the insert has it, otherwise the input. It passes the two key filters.
3. The detector takes the peak, or for Glue and Opto a 10 or 20 ms RMS scaled so that a sine reads its peak.
4. The curve gives a reduction in decibels, limited by `range`. `link` blends the louder channel with the own one.
5. A sliding maximum over look-ahead plus `hold`, then the release at the frame rate, then the attack at every sample. Times are one time constant (63 %).

Settings change every 16 frames with a 5 ms glide, counted from the start of the stream, so the result does not depend on host blocks. Latency is the look-ahead plus 39 frames at 2x or 45 at 4x.

## Styles

| Style | Difference from Clean |
| --- | --- |
| Punch | Two attack stages. The first part of a hit passes. |
| Glue | RMS. The attack takes up to three times longer while the reduction is small. |
| Opto | RMS, a knee 18 dB wider, and a release up to five times slower after long or deep reduction. |
| Variable-Mu | The ratio grows with the level, up to 20:1. The static curve is the resting point of a feedback loop, computed directly, so any attack is stable and an external key works the same. The release starts fast and ends slowly. |

## Automatic release

The crest factor of the key over 200 ms sets a factor from 0.25 (single peaks) to 3 (steady tone) on `release`. With a strong tone below about 160 Hz the time never falls below two periods. Automatic makeup adds half of the reduction of a full-scale signal, from the settings alone.

## Readings and listening

Readings: `input`, `key`, `reduction-left`, `reduction-right`, `output`. Listening controls: `listen` (Output, Difference, Key, Input) and `equal-loudness`. See [ADR-067](../decisions/0067-effects-edited-in-place.md). The query `static-curve` returns output level and reduction at rest for an input level.

## Desktop panel

`providers/native/compressor/panel/` ([ADR-068](../decisions/0068-dedicated-device-panels.md)): five seconds of input, output and reduction on one dB scale, the static curve with the place of the key level, meters with the peak of the last second, and the listening lamps. The outer ring of the threshold shows the key level. Closing the window ends listening.

## Older projects

Schemas 1 and 2 open with `threshold`, `ratio`, `attack`, `release` and `makeup` unchanged, a hard knee and automatic release off. They may sound slightly different, because the reduction is now smoothed in decibels.

## Evidence

`tests/unit/compressor.cpp` checks the curve of every style within 0.1 dB, times within 5 % from 44.1 to 192 kHz, automatic release, exact pass-through, mix, distortion on 60 Hz, aliasing, key alignment, block independence, allocation and older schemas. Every style must also equal an independent model, written from the published equations, within -120 dBFS.

Measured by hand on December 24, 2026, x86-64 GCC at 48 kHz:

- On a drum break and a full mix, every style equals the independent model with a residual of -132 dB or less.
- FFmpeg `acompressor`, another implementation, rests on the same levels within 0.01 dB for hard-knee ratios of 2, 4 and 10.
- 300 random settings at four sample rates: always finite, never louder than the input beyond 1 dB, the same output for every block size.
- Harmonic distortion of a 60 Hz tone at -10 dBFS, attack 10 ms, release 100 ms, threshold -18 dBFS, ratio 4:

| Style | Plain release | Automatic release |
| --- | --- | --- |
| Clean | -60 dB | -69 dB |
| Punch | -66 dB | -75 dB |
| Glue | -78 dB | -88 dB |
| Opto | -94 dB | -104 dB |
| Variable-Mu | -64 dB | -74 dB |

These figures show that the device does what this page says, not that its style constants resemble a given hardware unit. The owner found no distortion or surprise in the examples and asked to trust the measurements more than that listening. A comparison with commercial compressors is open.
