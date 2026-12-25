# Envelope

`kj.envelope` (schema 1) is the native envelope of MIX-009 ([#209](https://github.com/gabrielezed/kj-daw/issues/209)). Its one job is to move the volume and a filter of a channel each time something starts it. Compression by level belongs to the [Compressor](native-compressor.md), and fixed rhythms to the step gate. Code: `providers/native/envelope/`. Discovery publishes the parameters.

## Triggers

| `trigger` | Starts | Ends |
| --- | --- | --- |
| Notes | A note of the notes source between `note-low` and `note-high` ([ADR-087](../decisions/0087-notes-for-effects.md)). `velocity` shrinks soft notes. With Legato a note does not start it again while another is held | With the last held note |
| Level | The key reaches `threshold` | The highest level of 25 ms falls 3 dB below it |
| Hits | The key rises above its recent average and `threshold` | By itself: hits always play once |
| Tempo | Every `rate` from the start of the project | After `gate` percent of the interval. At 100 % it starts again without an end |

The key is the sidechain of the insert ([ADR-055](../decisions/0055-sidechain-keys.md)), or the input without one, after `key-low-cut` and `key-high-cut`. `hold-off` is the shortest time between two starts.

Hits compares a peak that falls in 12 ms with an average that rises in 20 ms and falls in 10 ms, both of the sound with less below 300 Hz. `sensitivity` sets the needed difference from 15 dB (0 %) to 3 dB (100 %). A steady tone from 41 Hz stays below 3 dB.

`lookahead` delays the sound by 1, 2 or 5 ms so that the envelope is open when a hit arrives. KJ compensates the delay. Notes and Tempo need none and wait with the sound.

## Shapes

- **ADSR** with a hold and a curve for each slope, in the shape of automation segments ([ADR-054](../decisions/0054-grid-effects-and-automation-shapes.md)). A new start leaves from the present value, so it makes no step. A stage takes at least 16 frames. One Shot runs attack, hold, decay and release whatever the trigger does.
- **Drawn**: 2 to 64 points with a curve towards the next. It takes `length`, or a note value with `length-sync`. `loop` repeats it while the trigger holds, and the last round ends. At rest it stays at its last point. A start in the middle is hidden by a 3 ms glide.

The points live in the opaque state. Mutations: `load-shape` (Pump, Pluck, Swell, Stutter, Line), `add-point`, `move-point`, `remove-point`. Queries: `shape-points` returns five points and their number, `envelope-curve` the value at a time after a trigger.

## Targets

With the envelope `e` from 0 to 1 and `volume` as `v` from -1 to 1:

```text
gain   = 1 - v (1 - e)   for v >= 0
gain   = 1 + v e         for v < 0
cutoff = cutoff x 2^(filter-amount x e / 12), from 20 Hz to 0.45 of the sample rate
```

At `volume` 0 without a filter the sound passes unchanged. The filters are trapezoidal state variable filters, tuned every 16 frames with straight lines between. Low 24 has its resonance in the second section.

## Any starting point

Playback that starts in the middle gives the same envelope as playback from the beginning. For Notes the host sends the recent past, and for Tempo the device replays the last 16 intervals. Level and Hits start at rest, because the earlier sound is gone. The result does not depend on the block size.

Readings: `envelope`, `key`, `trigger`. Listening control: `listen` (Output, Key).

## Desktop panel

`providers/native/envelope/panel/` ([ADR-068](../decisions/0068-dedicated-device-panels.md)). Corners and slopes of the ADSR can be dragged and are heard while they move. In a drawn line, a double-click adds or removes a point, and an edit is heard when it is released. The strip beside it shows the last five seconds: the envelope, a mark for each start, and the key with the threshold. Only the controls of the chosen trigger and shape are shown.

## Evidence

`tests/unit/envelope.cpp` checks stages, triggers, alignment, starts in the middle, blocks, memory, clicks and limits. `tests/desktop/EffectVerification.cpp` drives the panel.

On four bars of a synthetic amen break at 172 BPM, Hits at the default sensitivity starts 31 times, each within 2 ms of a sixteenth. Faint hits after a loud one are left out, and 85 % finds 36.
