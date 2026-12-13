# Black Voltage — failed owner listening test

## Result

**Owner listening acceptance: FAIL.** The prompt was “Create a dark trap rage beat of nearly 2 minutes of length. Make the chorus repeat 3 times in total.”

Owner feedback, in the original wording:

> Ok sta volta non è passato il test, la canzone fa schifo e c'è una cacofonia gigantesca, scale discordanti che creano armonie dissonanti nemmeno in maniera interessante ma solo caotica e brutta.

The handoff led with duration, layer names, chorus count and a clean export. Those checks passed. The project re-rendered after reopening and the waveform had zero samples clipped. The owner rejected the harmony in the actual mix. Record these as independent outcomes. Use this archive as a negative musical fixture.

## Reproducible evidence

The local evidence bundle is `.local/reports/black-voltage-listening-fail/Black Voltage - Listening Failure Case.zip`. The untouched project and WAV are in `original/` inside that archive. The project has 72 bars at 146 BPM and three occurrences of the same linked 12-bar chorus. The 48 kHz stereo WAV runs 118.356 seconds. The source generators are under `source/`. `Verification.json` in `original/` is the contemporaneous technical report. `SHA256SUMS.txt` enumerates the archive members.

The listening excerpts cover bars 9–12, beginning at approximately 0:13.15 in the original. The first is cut from the delivered WAV. The other two use the same time range in native KJ renders of temporary copies, with only track solo settings changed. Compare the full mix, then the 808, saws and hook, then the two saw tracks by themselves.

| First chorus location | Observed nominal MIDI overlap | Repetition |
| --- | --- | --- |
| Bar 9, 0:13.672 | The square hook plays C6 (84) over B4 (71) in the right saw for 63.78 ms. This minor ninth crosses an accented phrase entrance. | Bars 33 and 53 |
| Bar 11, 0:16.446 onward | The right saw plays A4 (69) while the left plays A#3 (58). The same A/A# pitch-class conflict occurs in all four paired stabs, with overlaps of 186–342 ms. | Bars 35 and 55 |
| Bar 11, 0:16.442 and 0:17.369 | The square hook also plays A5 (81) against the left saw’s A#3 (58) for 187.07 and 207.62 ms. | Bars 35 and 55 |

These are measurable examples from the saved project. The overlap calculation uses MIDI note-on and note-off. Instrument release tails, timbre and what the listener finds convincing require additional evidence. The original generator gave separate MIDI lists to chords and hook notes and concatenated layer events. It checked the output format, clipping and chorus linkage, and skipped checking the combined pitched voicing at those entrances. Linked reuse propagated the same collisions to all three choruses.

To reproduce the event data, run `python audit-overlaps.py "original/Black Voltage.kj"`. To regenerate the excerpts, run `python create-listening-excerpts.py PATH_TO_KJ_HEADLESS "original/Black Voltage.kj" "original/Black Voltage.wav" listening-copy`.

| Artifact | SHA-256 |
| --- | --- |
| Original project | `be90a0a9d204f9bb9b233eb069da441dd4231cb7ebc367a1a9e2d74dc4d6fd2b` |
| Original master | `4a3852f487cfc426789d4f5327462a00c4a73b4525dfaa6047d8ffbf29065a09` |
| Headless renderer, MSVC Release, KJ 0.1.0-alpha.5 | `8d87f5147e38c07192ac159ac7f3c898997f8a9faf023d517801807f4ad1a0f7` |

The renderer is from KJ source `da04dd856b5d6df31ff33a08772ce69b8c08f3a7`. To rerun the original composition generator, keep both archived Python files together under `.local/productions` in a disposable KJ checkout with the matching build. Use a fresh output directory so the original delivery remains intact.

## Reasoning workflow for future compositions

1. Establish a harmonic map before writing MIDI. For each phrase, name the tonal center, chord changes, bass function and any intended chromatic notes. Give the bass, chord voicings and lead different musical jobs in a shared harmonic plan.
2. Prototype an editable four-bar section with just bass, harmony and hook. Inspect sounding overlaps on accented entries, long sustains and transitions. Ask whether an apparent clash is intentional, resolves, and serves the rhythm, register or mood. Keep the ensemble small enough to diagnose the interaction.
3. Listen to the full prototype and to pitched layers in isolation at matched levels. When listening is unavailable, state that explicitly and keep the result a candidate. The owner’s ears decide the musical gate.
4. Add percussion, fills and counterlines around the approved core. Expand linked sections after that check. Recheck transitions and the whole rendered arrangement.

## Proposed MCP follow-up

| Priority | Candidate capability | Acceptance using this fixture |
| --- | --- | --- |
| 1 | Revision-bound sounding-note query over an explicit time range and track set. Return project-time note occurrences with track, clip, source and note IDs. Include playable pitch, velocity and timing. Mark which ends reflect MIDI and which include an estimated instrument tail. Support owner-confirmed pitched, percussion and unclassified roles where samples make pitch ambiguous. | Locate bars 9, 11, 33, 35, 53 and 55 directly. Trace each repeated event to the same linked source without scanning every source or inferring drum roles from track names. |
| 2 | Evidence-oriented interval inspection on a pinned revision or candidate. Surface pitches, octave separation, overlap length and metric position. Allow an optional phrase harmonic map with authored intentional tensions. Return examples the agent can inspect. | Find the B/C and A/A# examples with their actual pitches and IDs. Compare with a separately labeled intentional tension that resolves, so the feature does not reject chromatic writing by rule. |
| 3 | Bounded excerpt comparison for selected tracks, with time-aligned A/B, a preview the owner can listen to, and revision/candidate provenance. Reuse scoped render access. | Reproduce the three archived listening views without persisting solo changes. Confirm that undo state, gain and the current project revision are preserved. |

The existing MCP route exposes notes and revision-pinned rendering, plus waveform, peak and RMS analysis. The next step is better evidence for musical choices and reusable auditions. Keep any future corrected version alongside this failed original so the comparison remains reproducible.

The owner reported positive listening feedback for Gammel By. The project and stereo WAV are retained under the local production archive Gammel By. The project SHA-256 is f029b9cb899086e7a3516b7ab336cd13c2386b8bd28bf14b1c432790e64b977e and the master SHA-256 is 6f8ee50bfaf66191ea4a6b9a12f030712c075406f0521d873d837f8e120b7591. Independent listening has not been run. MUSIC-INTELLIGENCE tracks future comparisons with and without optional guidance using the two listening cases. [Backlog](../roadmap/backlog.md)
