# Multiband Dynamics

`kj.multiband` (schema 1) is the native multiband dynamics device of MIX-007 ([#175](https://github.com/gabrielezed/kj-daw/issues/175)). Its one job is to control dynamics by frequency region, in both directions. A guaranteed ceiling, saturation and narrow tonal moves belong to other devices, as the issue lists. Code: `providers/native/multiband/`, with filters and delays from `providers/native/dsp/`. Discovery publishes the parameters.

## Signal path

```text
key or input -> band-pass of the band -> level -> two curves -> release, attack -> decibels
input -> look-ahead -> shelves of band 1 -> ... -> shelves of band 6 -> output
```

The sound is never split. A band is a high shelf of gain `G` at its lower edge and one of `1/G` at its upper edge, with the sections of `curves.hpp`. A band at 0 dB has equal numerators and denominators, so it changes neither level nor phase. An edge at 10 Hz or 30 kHz is open and has no filter.

- Every band listens to the input of the device, so the order of the bands does not matter.
- Two bands that meet use two shelves at the same edge, not the single shelf of `G_next / G_previous` that the issue proposed. Equal neighbors still act as one band. The number of filters then never changes while an edge moves on a lane, and neighbors may work on different parts of the stereo image.
- Gains and edges change on a grid of 16 frames of the stream, in straight lines between. The filters are trapezoidal state variable filters, and the lines run through the weights of their state update. Every tuning is a contraction in the same norm, and so is every mean of tunings, so the filters are stable under any movement. The prototype that the issue asked for first found no clicks, so the linear-phase alternative was not needed.
- A band that is switched on, or gets another target, starts at 0 dB, lets its filters hear two waves of its lower edge (5 to 50 ms), and then enters within about 5 ms.

## Dynamics

| | Negative range | Positive range |
| --- | --- | --- |
| Above the upper threshold | Compression | Upward expansion |
| Below the lower threshold | Expansion | Upward compression |

Each side has a threshold, a range and a ratio. Both sides add, then `mix` scales the sum and the band output in decibels, up to 60 dB. The ballistics follow the curve, as in the [compressor](native-compressor.md): a rising level passes the attack, a falling one the release first. Times are one time constant (63 %).

- **Bass stays clean.** The detector holds each half wave until the next, so a steady tone gives a steady gain. The held wave is that of the lowest strong tone below 160 Hz, but never longer than one of the lower edge of the band or of 20 Hz. The release never falls below two such waves. The attack is not limited, so hits on a bass band can still be caught.
- **Upward compression leaves noise alone.** It fades out between -60 and -80 dBFS.
- The gain follows the detector by one to two grid steps, 0.3 to 0.7 ms at 48 kHz. Look-ahead removes that and adds exactly its own length as latency. Without it the latency is zero.
- `link` blends the change of the louder channel with the own one. Mid and Side bands have one detector.
- `key` set to External listens to the sidechain of the insert ([ADR-055](../decisions/0055-sidechain-keys.md)), filtered by the band. Without a sidechain the band hears its input.

`validate` refuses overlapping bands, a low edge at or above the high edge, and a lower threshold above the upper one. A batch may pass through such states. A lane can still move edges over each other: the bands then add up.

## Operations, readings and listening

Mutations `add-band`, `remove-band`, `split-band`, `move-crossover` and `adjust-all`, and the query `band-curve`. Its result `reached` is the gain in the middle of the band: a narrow band with a gentle slope does not reach what its settings ask.

Readings: `bN-level`, `bN-cut` and `bN-boost` per band, `input` and `output`. Signals for analyzers: `input` and `output`. Listening controls: `difference`, `solo`, `key` and `equal-loudness` ([ADR-067](../decisions/0067-effects-edited-in-place.md)).

## Desktop panel

`providers/native/multiband/panel/` ([ADR-068](../decisions/0068-dedicated-device-panels.md)). The display draws each band with the reach of its two ranges, and a line with what all bands do at this moment. A click in free space adds a band. Edges and gains can be dragged; edges snap to a neighbor and then move together. Alt+drag changes the range above, Alt+Shift+drag the range below. Arrow keys choose a band and its output, Delete removes it. One gesture is one undo step. The outer ring of the thresholds shows the key level. Below, one band at a time has its knobs, and **Adjust all** offsets or tilts one setting of every band.

## Evidence

`tests/unit/multiband.cpp` checks each point of section 5 of the issue that a test can answer. Measured by hand on December 24, 2026, x86-64 GCC `-O3`:

| Check | Goal of #175 | Result |
| --- | --- | --- |
| Six different gains against the formula, three slopes | 0.1 dB | below 0.001 dB at 48 kHz |
| Distortion of 60 Hz with 6 dB of reduction, attack 0.1 to 10 ms, release 1 to 120 ms | -60 dB | -149 dB or better |
| Energy above 6 kHz that keyed 12 dB moves of 1 ms add to tones of 60 to 1,500 Hz | no audible step | -82 dB or lower, where one plain gain gives -81 dB or lower |
| CPU of six bands at 12, 24 and 48 dB per octave, 48 kHz | 1.5 % of a core at 24 | 1.0, 1.4 and 2.2 % on quiet runs; up to 1.5, 2.2 and 3.1 % while the shared machine was busy |

The owner approved sound and panel on December 24, 2026. A comparison with commercial processors is open.
