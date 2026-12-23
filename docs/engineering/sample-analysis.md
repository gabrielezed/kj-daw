# Sample analysis

What a recorded sample contains musically: notes, likely keys, phrases, cuts and tempo ([ADR-062](../decisions/0062-sample-analysis.md)). It reads an audio asset as recorded, or a frame range of it, and never changes the project. Estimates carry scores: compare them and listen. See the [measured accuracy](../verification/sample-analysis.md).

| Client | Entry |
| --- | --- |
| Desktop, Sampler | **Analyze** in the Analysis panel under a sampler's waveform, over the played part |
| Desktop, audio items | **Analyze** in Item Properties (F2), over the part of the recording that the item plays. No instrument is needed |
| Live | `analysis.asset`: `baseRevision assetId full\|frames [startFrame endFrame]`, then the [analysis job methods](render-analysis.md#live-methods) |
| MCP | `kj_analyze_asset`, then `kj_audio_job` with kind analysis |
| Headless | `kj-headless analyze-asset PROJECT ASSET_ID [START_FRAME END_FRAME]` |

The live job result holds `source` (session, revision and asset) and `sample`. Every frame is a position in the asset at its own rate.

| Field | Meaning |
| --- | --- |
| `algorithm`, `version` | `sample-analysis`, 1 |
| `startFrame`, `endFrame`, `sampleRateHz` | The analyzed range |
| `notes.texture` | `single`: one clear pitch for at least half of the sounding time. `unclear`: chords, several voices, noise or percussion; no segments are listed. `silent` |
| `notes.pitchedPercent`, `notes.tuningCents` | Share of the sounding time with one clear pitch, and the offset the notes share from A4 = 440 Hz |
| `notes.segments` | Contiguous `note`, `unpitched` and `silent` parts. A note adds `note` (MIDI), `cents`, `frequencyHz` (median) and `confidence` (0 to 100, how periodic the sound is) |
| `key.candidates` | Up to six keys, best first: `name`, `tonic` (0 is C), `scale` and `score` (0 to 100, how well the key fits). Empty without pitched sound or a fitting key |
| `key.scores` | The scores of all 24 keys: C to B major, then C to B minor. Moving the audio up by n semitones moves each score n places within its scale. Empty without candidates |
| `key.ambiguous`, `key.tuningCents` | True when the second key is close to the first: within 10 points, or up to 20 for a melody of fewer than 24 notes; the offset from A4 = 440 Hz |
| `key.sections` | Contiguous stretches with one key each: `startFrame`, `endFrame`, `name`, `tonic`, `scale`, `score` and `ambiguous`. More than one means that the key seems to change |
| `phrases` | Sounding stretches with at least 150 ms of pause between them |
| `cuts.items` | `frame`, `kind` (`phrase` or `note`) and `strength`: 50 to 100 for a phrase, growing with the pause, below 50 for a note or attack |
| `tempo.candidates` | Up to three: `bpm`, `confidence` (0 to 100, how regularly attacks repeat), `firstBeatFrame` and `loopBeats`, the length in beats when the range holds whole 4/4 bars, or null |

Lists carry `total` and `truncated`. Limits: 600 seconds, 2,048 segments and 1,024 cuts. Notes shorter than 60 ms are not reported, and up to 50 ms of unpitched sound right before a note, such as a consonant, belongs to it. A part is silent below -60 dBFS or 50 dB under the loudest moment. A pause lies 30 dB under the loud parts, or just above louder background noise.

## How the key is found

A single voice or melody is judged by its notes over time: how long each pitch class sounds, on which notes phrases and long notes come to rest, how the melody ends, and falls from the fifth to the tonic. Later rests count more. Chords and mixes have no separate notes, so only the time each pitch class sounds counts there. Longer material gives a safer answer: a whole song is usually enough, a few seconds often fit several keys. A stretch of its own needs at least 5 seconds, and a move to a relative key, which shares every note, is not split.

## Using it on an audio item

Item Properties shows the notes and key stretches as the item plays them, with its pitch and length applied. **Match Key** beside the chosen key and scale sets the item's pitch with `audio-regions.set-time-pitch` in one undo step. An agent does the same: analyze the asset over the item's source frames, choose the change of at most 6 semitones with the best entry of `key.scores` for the target, and set it as the item's pitch in cents.

## Using it in the Sampler

These are [declared operations](../decisions/0036-provider-semantic-operations.md) of `kj.sampler`, with preview and shared undo. They read at most 120 seconds of the played region.

| Operation | Effect |
| --- | --- |
| `slice-phrases` (`pause=i:150`) | Starts a slice at each phrase, after a pause of at least that many ms. The longest pauses win when there are more than 64 phrases |
| `add-marker` (`position=f:35`) | Splits the slice at that percent of the played region |
| `remove-marker` (`index=i:1`) | Joins the two slices beside a boundary |
| `join-slices` | Removes every boundary |
| `suggest-transpose` (`key=i:9,scale=i:1`) | Query: the change of at most 6 semitones, and cents, that makes the region fit the key (here A minor), with the fit before and after. `key` and `scale` in the result are the likely key |
| `match-key` (same arguments) | Sets Transpose and Fine Tune to that change |

Slices play on consecutive keys from Root Note. To use cuts from the analysis, send `join-slices` and one `add-marker` per cut in one batch: `position = 100 × (frame − start) / (end − start)`, where start and end are the frames of the played region.

In the desktop, **Phrases**, **Notes** and **Beats** propose dashed cuts over the waveform. Drag a cut to move it, Alt+click to add one, double-click to remove one. **Apply** writes them in one undo step; applied cuts move with the same gestures. The chosen key and scale beside **Match Key** are the target.
