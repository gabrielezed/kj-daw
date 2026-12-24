# Sample fit

"Does it sit well here?" for an audio item over what plays under it ([ADR-063](../decisions/0063-confirmed-tempo-and-fit-advice.md)). It is advice: it never changes the project, never applies itself, and always says why. Listening decides.

| Client | Entry |
| --- | --- |
| Desktop | **FITS HERE?** in Item Properties (F2) of an audio item |
| Live | `analysis.fit`: `baseRevision regionId milliBpm\|0 [trackId,...]`, then the [analysis job methods](render-analysis.md#live-methods) |
| MCP | `kj_analyze_fit` (`region_id`, optional `milli_bpm` and `tracks`), then `kj_audio_job` with kind analysis; read `fit` |
| Headless | `kj-headless fit PROJECT REGION_ID [--base TRACK,...] [--bpm BPM]` |

Without tracks, the base is everything that sounds under the item, whatever is soloed. With tracks, only those are heard, even when muted by another solo. The item is judged even when it is muted. `milliBpm` assumes a tempo of the recording for this comparison; 0 uses the [confirmed one](sample-analysis.md#confirming-the-tempo).

| Field | Meaning |
| --- | --- |
| `algorithm`, `version` | `sample-fit`, 1 |
| `current` | `stretch`, `pitch` (cents) and `start` (tick) of the item now |
| `tempo.basis` | `confirmed`, `requested`, `proposed` (nobody confirmed it) or `none` |
| `tempo.stretch`, `tempo.start` | What brings the recording to the project tempo, its half or its double, and its bars onto the project's bars. Null when impossible or unknown |
| `tempo.inTime`, `tempo.compared` | Nothing would change; the notes were compared at that stretch and start, which needs a confirmed or requested tempo |
| `tempo.variable`, `tempo.candidates` | As in the [sample analysis](sample-analysis.md) |
| `tuning` | Offsets from A4 = 440 Hz and `correctionCents` for the item, null when either side has no clear tuning |
| `base` | `tracks` with a pitch, and the `scales` of the base |
| `shifts` | For -6 to +6 semitones from how the item sounds now: `score` (0 to 100, only for comparing shifts), `clashPercent` (sounding time a semitone away from the base), `insidePercent` (notes inside a scale of the base) and `roughnessPercent` |
| `clashes.items` | Up to 64, in time order: ticks, `bar`, `beat`, `sampleNote`, `baseNote`, `text`, `track` and `strength`. `total` counts all |
| `advice.answer` | `fits`, `some-clashes`, `many-clashes`, or `not-assessable` for drums, noise, an unpitched base or notes that never meet |
| `advice.reasons` | `code` and `text`, the most important first |
| `advice.proposals` | Up to three, best first: `semitones` and `set`, the exact `stretch`, `pitch` and `start` to write. When the item fits, only a change of tempo or tuning is left |
| `advice.closeAlternatives` | The first two are about as good. Listen to both |

To act, write one proposal in one transaction: `audio-regions.set-time-pitch` with its stretch and pitch, and `audio-regions.move` with its start.

## How it compares

The item is rendered alone and each base track on its own, from the same revision. A single voice is read note by note. Tracks whose instrument sounds its notes as written use the written notes; others are read from their spectrum. Quiet tracks count less. Notes a semitone apart rub most, then a minor ninth, then a major seventh. Contacts shorter than 350 ms count less, first beats more. Clashes weigh 55 points, notes outside the scales of the base 25 and roughness between partials 20. An item `fits` with at most 10% clashing time and 85% of its notes in scale. A shift is proposed only when it gains at least 8 points.

Limits: 600 seconds per item, one analysis job at a time, cancellation. Intended tension, such as a major seventh chord under its root, can read as a clash.

## In the desktop

Thirteen lamps glow with the score of each transposition and carry it as a number; proposals have a ring. Choosing one updates the red strip under the waveform, where a click moves the playhead to a clash and names both notes. **TRY** plays the item with the choice over the base without changing the project. **APPLY** is one undo step. **BASE** chooses the tracks. After Apply, the advice does not question the choice; it is taken back when the item, the base or the question changes.
