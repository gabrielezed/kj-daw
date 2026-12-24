# Equalizer

`kj.eq` (schema 3) is the native equalizer of MIX-006 ([#174](https://github.com/gabrielezed/kj-daw/issues/174)). Its one job is to shape tone precisely, with bands that can react to the sound. Compression with manual times belongs to the compressor and to multiband dynamics (#175). Code: `providers/native/equalizer/`, with filters and transforms from `providers/native/dsp/`. Discovery publishes the parameters.

Sixteen bands of ten parameters, `b1-` to `b16-`, and four global ones. The number of a band never changes, also when another one is removed. A band that is off costs nothing. The bands run in series.

## Static bands

- **Curves up to the top.** Each second-order section is fitted to the magnitude of its analog model by least squares (`dsp/matched.hpp`), instead of the bilinear transform, which squeezes high frequencies. A cut is the exact inverse of the same boost.
- **Filters that move.** Each section runs as a trapezoidal state-variable filter. Settings change every 16 frames and coefficients follow a straight line in between, so fast sweeps stay stable and make no steps.
- **Slopes** are Butterworth cascades, and `q` acts on the section with the strongest resonance. **Tilt** is a chain of real poles and zeros at even distances in octaves.
- **Placement** adds only the difference, so a band on Left or Right leaves the other channel bit for bit as it was, and one on Mid or Side leaves the other part free of its sound.
- A band that is switched, or changes its shape, slope or placement, fades over about 5 ms.

Largest error against the analog curve, 20 Hz to 20 kHz. The goal of #174 is 0.5 dB for bells and shelves, Q 0.1 to 10, up to 18 dB:

| Shape | Error at 44.1 kHz |
| --- | --- |
| Bell | 0.38 dB |
| Shelves, 6 to 24 dB/oct | 0.37 dB |
| Shelves, 48 and 96 dB/oct | 0.62 and 1.42 dB |
| Low cut, 24, 48 and 96 dB/oct, corner near the top | 0.60, 1.55 and 2.8 dB |
| High cut, up to 24, 48 and 96 dB/oct | 0.40, 0.62 and 1.12 dB |
| Notch, tilt | 0.94 dB, 0.40 dB |

Exceptions to the goal are the steep shelves above. Errors also grow for a strong resonance close to the top. All of these are at the top of the spectrum and shrink at higher sample rates.

## Dynamic bands

A bell or shelf with a `range` moves its gain by up to that much, on top of `gain`. It hears its own input, or the insert key with `key` on External, through a filter around its frequency. Above `threshold`, with a knee of 6 dB, each decibel moves the gain by 0.6 dB until the range is reached.

Times are automatic. Low bands are slower, because a fast gain would follow the wave itself: the attack is 1.5 periods, from 1 to 20 ms, and the release 40 ms plus 25 periods. A single hit reaches only a fast follower. A sustained level also fills a slow one, which recovers four times slower.

## Linear phase

`phase` on Linear replaces the filters with one symmetric impulse response of the same magnitude, by partitioned convolution. Latency in frames:

| `resolution` | 44.1 and 48 kHz | 88.2 and 96 kHz | 176.4 and 192 kHz |
| --- | --- | --- | --- |
| Medium | 5,120 | 10,240 | 20,480 |
| High | 9,216 | 18,432 | 36,864 |
| Very High | 17,408 | 34,816 | refused |

The last one would exceed the 65,536 frames that KJ compensates ([ADR-031](../decisions/0031-serial-compensation-proposal.md)). `phase` and `resolution` need a new instance.

- **All work runs on the audio thread**, in small steps at fixed frames. #174 proposed a worker for new responses. Without one, a render equals playback, the result does not depend on host blocks, and no block pays for a long transform.
- **One convolution for all placements.** Left and right travel as one complex signal, and any mix of stereo, left, right, mid and side bands is `a * z + b * conj(z)`. So the second stage and doubled latency that #174 expected are not needed.
- **Changes land with their sound.** A new setting waits until the sound that entered with it leaves, then the responses blend over two partitions. While a setting moves without pause, the response follows in steps.

Limits:

- Several dynamic bands that overlap are added, where the filters multiply. They agree while one band moves, and at rest.
- With many dynamic bands the responses take longer to follow a setting, up to 0.36 s with 16.
- Very High does not move ranges. The bands stay at their `gain`.
- The movement readings run ahead of the sound by the latency.
- Linear phase puts part of the ringing before a hit. That is its nature, so prefer Zero Latency for kicks and steep low cuts.

## Operations

| Operation | Kind | Meaning |
| --- | --- | --- |
| `add-band` | mutation | Sets up the first band that still has all its defaults, so a band that is only off keeps its settings |
| `remove-band` | mutation | Returns one band to its defaults |
| `response` | query | Gain and phase at a frequency, of one band or of all, for one part of the stereo sound |

## Readings, signals and listening

Readings: `b1-movement` to `b16-movement` (decibels that a range adds now), `input` and `output`. Signals: `input`, `output` and `key`, from which the panel draws spectra and `transport.meters` returns third-octave levels ([ADR-072](../decisions/0072-signals-of-running-effects.md)). Listening controls, never saved or exported: `solo` (one band's region), `difference` and `equal-loudness`.

## Desktop panel

`providers/native/equalizer/panel/` ([ADR-068](../decisions/0068-dedicated-device-panels.md)) shows the spectra, the curve and one point per band. Double-click adds a band with a shape that suits the place. Drag moves the chosen bands, the wheel changes Q, and Alt-drag changes the range. One gesture is one undo step. A frozen spectrum lets a bell be pulled out of a peak. Another track or group can be drawn over the sound, to see what masks what. Frequencies accept `2k` or `A4`.

## Older projects

Schemas 1 and 2 open with their one band as band 1, and their automation lanes move to `b1-frequency`, `b1-gain` and `b1-q`. The meaning of Q for a bell changed with the gain, so an old `resonance` lane is converted with the saved gain and shape. It is exact while the gain is not automated too. High bands sound slightly different, because the old filter was wrong there.

## Evidence

`tests/unit/equalizer.cpp` measures the curves, the null of boost and cut, exact pass-through, latency and symmetry of linear phase, sweeps, ranges, the key, placements, block independence, allocation, broken samples, older projects with automation, and the operations. `--verify-effect-ui` drives the panel's gestures.

Measured by hand on December 24, 2026, x86-64 GCC `-O3`, Xeon at 2.3 GHz, stereo at 48 kHz, blocks of 256 frames, percent of one core:

| Setting | CPU | Goal of #174 |
| --- | --- | --- |
| 8 and 16 static bells | 0.44 %, 0.72 % | 0.5 % for 8 |
| 8 and 16 dynamic bells | 1.1 %, 2.0 % | |
| 16 bands at 96 dB/oct | 3.7 % | |
| Linear, 8 static, Medium, High, Very High | 0.6 %, 0.7 %, 0.9 % | 2 % at High |
| Linear High while a band is swept | 4.3 % | |
| Linear High, 8 and 16 dynamic | 4.1 %, 7.4 % | |

The slowest block took 11.4 % of its time. The owner approved the sound and the panel on December 24, 2026. A comparison with commercial equalizers is open.
