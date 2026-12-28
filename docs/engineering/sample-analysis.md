# Sample analysis

What a recorded sample contains musically: notes, likely keys, scales, phrases, cuts and tempo ([ADR-062](../decisions/0062-sample-analysis.md), [ADR-063](../decisions/0063-confirmed-tempo-and-fit-advice.md)). To ask whether it suits the arrangement, see [sample fit](sample-fit.md). It reads an audio asset as recorded, or a frame range of it, and never changes the project. Estimates carry scores: compare them and listen. See the [measured accuracy](../verification/sample-analysis.md).

| Client | Entry |
| --- | --- |
| Desktop, Sampler | **Analyze** in the Analysis panel under a sampler's waveform, over the played part |
| Desktop, audio items | **Analyze** in Item Properties (F2), over the part of the recording that the item plays. No instrument is needed |
| Live | `analysis.asset`: `baseRevision assetId full\|frames [startFrame endFrame] [summary [phraseOffset]] [cuts [cutOffset]]`, then the [analysis job methods](render-analysis.md#live-methods) |
| MCP | `kj_analyze_asset` (`summary`, `phrase_offset`, `cuts`, `cut_offset`), then `kj_audio_job` with kind analysis |
| Headless | `kj-headless analyze-asset PROJECT ASSET_ID [START_FRAME END_FRAME] [--summary [OFFSET LIMIT]] [--cuts [OFFSET LIMIT]]` |

The live job result holds `source` (session, revision and asset) and `sample`. Every frame is a position in the asset at its own rate.

| Field | Meaning |
| --- | --- |
| `algorithm`, `version` | `sample-analysis`, 2 |
| `startFrame`, `endFrame`, `sampleRateHz` | The analyzed range |
| `notes.texture` | `single`: one clear pitch for at least half of the sounding time. `unclear`: chords, several voices, noise or percussion; no segments are listed. `silent` |
| `notes.pitchedPercent`, `notes.tuningCents` | Share of the sounding time with one clear pitch, and the offset the notes share from A4 = 440 Hz |
| `notes.segments` | Contiguous `note`, `unpitched` and `silent` parts. A note adds `note` (MIDI), `cents`, `frequencyHz` (median) and `confidence` (0 to 100, how periodic the sound is) |
| `key.candidates` | Up to six keys, best first: `name`, `tonic` (0 is C), `scale` and `score` (0 to 100, how well the key fits). Empty without pitched sound or a fitting key |
| `key.scores` | The scores of all 24 keys: C to B major, then C to B minor. Moving the audio up by n semitones moves each score n places within its scale. Empty without candidates |
| `key.ambiguous`, `key.tuningCents` | True when the second key is close to the first: within 10 points, or up to 20 for a melody of fewer than 24 notes; the offset from A4 = 440 Hz |
| `key.sections` | Contiguous stretches with one key each: `startFrame`, `endFrame`, `name`, `tonic`, `scale`, `score` and `ambiguous`. More than one means that the key seems to change |
| `scales` | Every set of seven notes that holds nearly all of the sound, best first: `names` (the same notes as major, minor, modes or harmonic minor), `notes`, `insidePercent`, `outside` (heard, not in the scale) and `unused` (in the scale, never heard) |
| `phrases` | Sounding stretches with at least 150 ms of pause between them |
| `bar`, `beat`, `beats` | On phrases and, without `beats`, on cuts, once the tempo is confirmed. Bar 1 starts at the confirmed first beat; a pickup lies in bar 0 |
| `summary` | On request, instead of note segments and unpaged phrases: pages of up to 128 phrases with `total`, `offset`, `nextOffset` and `items`. Each has its range, position, `lowest` and `highest` note, and per `bar` up to four main `notes` with their percent |
| `cuts` | Proposed cuts with `total`, `truncated`, `items` (`frame`, `kind` as `phrase` or `note`, and `strength`: 50 to 100 for a phrase, growing with the pause, below 50 for a note or attack). Unpaged replies return up to 1,024 cuts with `offset`, `nextOffset` and, when `truncated` is true, `coveredEndFrame` (the last frame covered by the kept cuts). Requesting `cuts` pages all cuts in order (256 per page in live/MCP, also past 1,024) with `offset` and `nextOffset`, omitting raw note segments and unpaged phrases; it can be used alone or with `summary`. `summary` alone leaves `cuts.items` empty with the real `total` |
| `tempo.confirmed` | `bpm`, `firstBeatFrame` and `beatsPerBar` that somebody confirmed, or null |
| `tempo.candidates` | Up to three, ordered best first by `score`: `bpm`, `confidence` (0 to 100, how regularly attacks repeat), `score` (the ranking score that decides the order, combining `confidence` with tempo preference, loop-length fit, beat alignment and matching file/name hints; unbounded above 100), `firstBeatFrame`, `loopBeats` (the length in quarters when the range holds whole bars, or null), `firstBarFrame`, `beatsPerBar` and `origin`: `rhythm`, `length` (also a whole loop), `file` (also written in the name or file) or `voice` (note starts alone, a weak hint). Follow the candidate order (or `score`), not `confidence`: a half- or double-tempo candidate can have a higher `confidence` while ranking lower |
| `tempo.variable` | When the tempo moves: `slowestBpm`, `fastestBpm` and `beatFrames`. Null otherwise |

Lists carry `total` and `truncated`. Limits: 600 seconds, 2,048 unpaged segments and 1,024 unpaged cuts (paged cuts reach every cut in the analyzed range). Notes shorter than 60 ms are not reported, and up to 50 ms of unpitched sound right before a note, such as a consonant, belongs to it. A part is silent below -60 dBFS or 50 dB under the loudest moment. A pause lies 30 dB under the loud parts, or just above louder background noise.

## Confirming the tempo

An analysis only proposes. `assets.set-tempo` (`asset milliBpm firstBeat beatsPerBar`, with `firstBeat` in frames of the asset) keeps the tempo that a person confirmed with the recording, and `assets.clear-tempo` forgets it. Asset lists return it as `tempo`. Every item, sampler and agent that uses the recording shares it.

In the desktop, the **Tempo** panel of Item Properties (F2) shows the proposals. Pick one, type a BPM, use **÷2**, **×2** or **TAP**, drag **First beat** over the waveform, or drag the second mark and type how many beats lie between the two. **CLICK** plays the recording with a metronome that follows each change. **CONFIRM TEMPO** is one undo step. An agent that was told "it is at 92" sets it; without that, it shows the candidates and asks.

The tempo of a voice alone is a guess: half, double and the off-beat are common errors.

## How the key is found

A single voice or melody is judged by its notes over time: how long each pitch class sounds, on which notes phrases and long notes come to rest, how the melody ends, and falls from the fifth to the tonic. Later rests count more. Chords and mixes have no separate notes, so only the time each pitch class sounds counts there. Longer material gives a safer answer: a whole song is usually enough, a few seconds often fit several keys. A stretch of its own needs at least 5 seconds, and a move to a relative key, which shares every note, is not split.

## Using it on an audio item

Item Properties shows the notes and key stretches as the item plays them, with its pitch and length applied. **Match Key** beside the chosen key and scale sets the item's pitch with `audio-regions.set-time-pitch` in one undo step. An agent does the same: analyze the asset over the item's source frames, choose the change of at most 6 semitones with the best entry of `key.scores` for the target, and set it as the item's pitch in cents.

## Using it in the Sampler

These are [declared operations](../decisions/0036-provider-semantic-operations.md) of `kj.sampler`, with preview and shared undo. They read at most 120 seconds of the played region.

| Operation | Effect |
| --- | --- |
| `detect-slices` (`sensitivity=f:50,threshold=f:0.001`) | Starts a slice at each hit, at most 5 ms before it. For drums and other sounds with attacks |
| `count-attacks` (query, same arguments) | How many hits that finds, and whether the 64 slice limit leaves some out |
| `slice-phrases` (`pause=i:150`) | Starts a slice at each phrase, after a pause of at least that many ms. The longest pauses win when there are more than 64 phrases |
| `add-marker` (`position=f:35`) | Splits the slice at that percent of the played region |
| `remove-marker` (`index=i:1`) | Joins the two slices beside a boundary |
| `join-slices` | Removes every boundary |
| `suggest-transpose` (`key=i:9,scale=i:1`) | Query: the change of at most 6 semitones, and cents, that makes the region fit the key (here A minor), with the fit before and after. `key` and `scale` in the result are the likely key |
| `match-key` (same arguments) | Sets Transpose and Fine Tune to that change |

Slices play on consecutive keys from Root Note. To use cuts from the analysis, send `join-slices` and one `add-marker` per cut in one batch: `position = 100 × (frame − start) / (end − start)`, where start and end are the frames of the played region.

In the desktop, **Phrases**, **Notes** and **Beats** (on the confirmed tempo, if there is one) propose dashed cuts over the waveform. Drag a cut to move it, Alt+click to add one, double-click to remove one. **Apply** writes them in one undo step; applied cuts move with the same gestures. The chosen key and scale beside **Match Key** are the target.
