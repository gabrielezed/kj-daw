# Limiter

`kj.limiter` (schema 3) is the native true-peak limiter of MIX-005 ([#173](https://github.com/gabrielezed/kj-daw/issues/173)). Its one job is to hold a true-peak ceiling, loud and clean. Clipping, multiband work, tone and dither belong to other devices, as the issue lists. Code: `providers/native/limiter/limiter.cpp`, with filters, sliding maximum and delays from `providers/native/dsp/`. Discovery publishes the 8 parameters.

## Signal path

```text
input -> gain -> low-pass -> upsample --+--> delay ------------------> x -> downsample -> output
                                        +-> peak per frame -> need -> gain computer ^
```

1. The low-pass is flat to 20 kHz at 44.1 kHz and leaves nothing near half the sample rate. The last filter would remove that part anyway, after the gain was decided, and so change the shape of peaks that already fit.
2. The gain stage runs at 4, 8 or 16 times the rate. The detector always runs at 8 times or more, and a parabola through three samples finds the peak between them.
3. `need` is what each channel lacks to the ceiling, in decibels, once per frame. `link` blends the larger need with the own one, which is never below the own need.
4. The gain computer returns one gain per frame. The gain stage multiplies once, in a straight line from frame to frame.

There is one detector and one multiplication, with no intermediate signal. Keep it that way: section 5 of the issue explains the patent reason.

## Why the ceiling holds

- A sliding maximum holds each need for the whole look-ahead, plus 12 frames before and after the peak. The release and the sustained follower can only raise it.
- Two running means smooth the result. Together their weights sum to one over the look-ahead, and a mean of values that are all large enough is large enough. They use whole numbers, so they are exact and never drift.
- A straight line between two gains that are both low enough stays low enough. The computer can therefore run once per frame instead of at the high rate, which the issue proposed.
- So no oversampled value passes the internal ceiling at any setting. The last filter can still add a little, because it mixes neighbors with different gains. The 12 extra frames keep that below 0.1 dB, and the internal ceiling is 0.1 dB lower than `ceiling`.
- A new look-ahead or style warms up a second gain computer beside the first. Then the two blend for 10 ms. Both gains are low enough, so every blend is.

A moving `ceiling` applies to the sound that enters with it. Settings change every 16 frames with a 5 ms glide.

## Release and styles

With automatic release off, the reduction falls with one time constant (63 %), `release`. With it on, two followers work together:

- The fast one recovers after single peaks.
- The slow one follows the sustained need: gaps shorter than 30 ms are closed, then parts shorter than 60 ms are left out. A bass note keeps its full reduction without following its cycles. A single hit leaves nothing. This follower always hears the louder channel, so the image does not drift.

| Style | Smoothing | Fast recovery | Sustained rise | Sustained recovery |
| --- | --- | --- | --- | --- |
| Transparent | 1 x look-ahead | 0.1 x release | 0.4 x release | 3 x release |
| Balanced | 0.75 x look-ahead | 0.06 x release | 0.75 x release | 1.5 x release |
| Loud | 0.5 x look-ahead | 0.03 x release | 1.5 x release | 0.75 x release |

## Latency, readings and listening

The longest look-ahead is always reserved, so only `oversampling` changes the latency, and it needs a new instance. At 48 kHz the latency is 421, 425 or 426 frames for 4x, 8x and 16x, about 8.8 ms.

Readings: `input` (true peak after Gain), `reduction-left`, `reduction-right`, `output`. The output reading is computed from the detector and the gain. Listening controls: `listen` (Output, Difference) and `equal-loudness` ([ADR-067](../decisions/0067-effects-edited-in-place.md)).

The panel in `providers/native/limiter/panel/` shows five seconds of input, output and reduction with the ceiling as a dashed line ([ADR-068](../decisions/0068-dedicated-device-panels.md)). It shares its screens with the compressor through `providers/native/panel/level_screens.hpp`.

## Older projects

Schemas 1 and 2 open with `ceiling` and `release` unchanged, `link` at 100 % and automatic release off, which is how the earlier limiter worked. They may sound slightly different.

## Evidence

`tests/unit/limiter.cpp` measures the output with a separate 16x meter. It covers the tones of EBU Tech 3341, tones up to 0.48 of the rate, noise, square waves, clicks and bursts, over every style and oversampling and a rotating choice of gain up to 24 dB, look-ahead, release, link and rate. It also covers moving settings, latency, the null below the ceiling, bass distortion, recovery, link, block independence, allocation, broken samples and older schemas.

Measured by hand on December 24, 2026, x86-64 GCC `-O3`, Xeon at 2.3 GHz:

| Check | Goal of #173 | Result |
| --- | --- | --- |
| True peak above the ceiling, worst of 16 signals, all styles, 4 look-aheads, 6 and 24 dB of gain | 0.1 dB at 4x, 0.05 dB at 8x and 16x | 0.03 dB at 4x with 0.1 ms of look-ahead, otherwise below the ceiling; at 44.1, 48 and 96 kHz |
| Two full songs, 3, 6 and 9 dB of gain, all styles, ceiling -1 dBTP | as above | -1.08 dBTP or less |
| Null below the ceiling, up to 19.9 kHz | -100 dB | -111 dB |
| Distortion of 50 Hz, 6 dB over, Transparent, automatic release | -50 dB | -149 dB |
| Gain back within 0.1 dB after a click, automatic release, 12 dB over | 100 ms | 96, 58 and 29 ms |
| CPU of one core, stereo at 48 kHz | 1 % at 4x, 2 % at 8x | 1.1 %, 1.3 %, 2.0 % at 16x |

Short interpolation filters read higher. FFmpeg `ebur128` shows -0.9 dBTP for one of the songs with a ceiling of -1, and the same resampler with a longer filter agrees with our meter. KJ's own `loudness` analysis also has a short filter and reads up to 0.25 dB high on white noise. With automatic release off, a 200 ms release follows a 50 Hz tone: distortion is then about -41 dB.

Listening by the owner and a comparison with commercial limiters are open.
