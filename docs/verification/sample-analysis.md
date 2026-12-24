# Sample analysis accuracy

Evidence for [ADR-062](../decisions/0062-sample-analysis.md) and [ADR-063](../decisions/0063-confirmed-tempo-and-fit-advice.md), December 23 and 24, 2026, Linux release build. Notes, keys and cuts were measured with `sample-analysis` version 1 and their method is unchanged in version 2. Tempo is version 2. Fit is `sample-fit` version 1.

## In the test suite

`tests/unit/sample_analysis.cpp` plays a generated melody of eight notes at 8, 44.1, 48 and 96 kHz: every note is found within 0.1 semitone and 50 ms at both ends. A vibrato of half a semitone each way stays one note. Four generated chords and noise report no notes. The same file checks known keys, an ambiguous fifth, melodies on the same notes that rest on C or on A, a change of key, phrase cuts, loops at 92, 120 and 140 BPM, limits and cancellation.

## Notes: rendered instruments

Three random melodies of 40 legato notes (125 to 500 ms) per instrument, rendered with FluidSynth and the FluidR3 soundfont without reverb. A note counts when its pitch is within half a semitone and its start within the tolerance. Recall is the share of played notes found, precision the share of reported notes that were played.

| Instrument | Recall 50 ms | Precision 50 ms | Recall 100 ms | Precision 100 ms |
| --- | --- | --- | --- | --- |
| Clarinet | 1.00 | 1.00 | 1.00 | 1.00 |
| Trumpet | 0.95 | 1.00 | 0.95 | 1.00 |
| Electric piano | 0.95 | 1.00 | 0.95 | 1.00 |
| Bass | 0.80 | 0.87 | 0.92 | 1.00 |
| Flute | 0.76 | 0.76 | 0.99 | 1.00 |
| Tenor sax | 0.81 | 0.72 | 0.84 | 0.75 |
| Piano | 0.59 | 0.61 | 0.90 | 0.93 |
| Nylon guitar | 0.65 | 0.69 | 0.78 | 0.83 |
| Celesta | 0.65 | 0.68 | 0.80 | 0.83 |
| Violin | 0.51 | 0.54 | 0.81 | 0.86 |
| Voice "ooh" | 0.58 | 0.38 | 0.82 | 0.53 |
| Cello | 0.12 | 0.15 | 0.39 | 0.45 |
| Choir | 0.02 | 0.02 | 0.06 | 0.05 |

Starts suffer where the previous note still rings or the attack is slow. The voice patch is reported with extra notes. The cello misses many short notes. The choir is several detuned voices: two of its three melodies read `unclear`, and the third lists wrong notes.

## Notes: synthetic sung voice

Three melodies of 20 sung syllables from the Festival singing mode, compared by order because the synthesizer moves the timing: 19, 20 and 16 of 20 notes were found in order, among 27, 28 and 23 reported. The extra notes are glides and split syllables.

## Notes: mixes and chords

Major, minor, seventh and power chords from piano, strings, organ, guitar and saw patches had at most 10% of clear pitch and list no notes. Drum loops and a full arrangement read `unclear`. One finished song with a strong lead read `single` at 62%, and its notes are not a transcription of the song.

## Keys

### Folk songs

480 songs of the Essen folk song collection (as distributed with music21 9.3.0), whose encodings name the tonic. The scale is read from the thirds above it. Each is rendered as a bare melody with a voice "ooh", clarinet, violin or trumpet patch, in a random transposition. Weights were tuned on one half; the numbers are from the other 240.

| Material | Songs | Right key first | In the first three | `ambiguous` | Wrong first without `ambiguous` |
| --- | --- | --- | --- | --- | --- |
| All | 240 | 90% | 97% | 25% | 0.8% |
| Major | 133 | 96% | 100% | 14% | 0% |
| Minor | 107 | 83% | 94% | 37% | 1.9% |

Pitch classes alone, the method before this one, gave 53%, 80% and 10.8% wrong without warning. That was measured on the tuning half. 1.7% of the songs were split into sections although the collection names one key.

### Fragments

Excerpts of the same held-out songs, scored against the key of the whole song. Some passages really are in another key, which these numbers count as errors.

| Length | Excerpts | Right key first | In the first three | `ambiguous` | Wrong first without `ambiguous` |
| --- | --- | --- | --- | --- | --- |
| 5 s | 110 | 48% | 75% | 77% | 14% |
| 10 s | 98 | 66% | 86% | 59% | 7% |
| 20 s | 44 | 52% | 75% | 50% | 20% |

A key heard in a fragment is a hint, and `ambiguous` does not catch every error.

### Changes of key

Forty pairs of songs joined into one file. Of 33 pairs in unrelated keys, 26 were split, all within 2 s of the change, and 21 had both keys right. One of 3 pairs a fifth apart was split. None of 4 pairs in the same or a relative key was.

### Known tunes

Ten known tunes (five major, five minor) in random keys, rendered with piano, organ, violin, flute, choir, bass, strings and a saw lead.

| Material | Files | Right key first | In the first two | In the first three | Wrong first without `ambiguous` |
| --- | --- | --- | --- | --- | --- |
| Melody alone | 80 | 70% | 83% | 86% | 5% |
| Melody with four chords | 60 | 97% | 100% | 100% | 0% |

These excerpts are short. "Für Elise" and the Dorian "Drunken Sailor" cause most of the errors; the second fits neither scale. White noise and three drum loops report no key.

## Tempo

Six drum patterns (rock, house, hip hop, drum and bass, trap, break) of one, two and four bars at 80 to 178 BPM. Eighteen are exact loops. Eighteen start 0.37 s into the pattern with 4 ms of random timing.

Synthetic, like the rest of this section. "Right" allows 1.2%. Version 1 is in brackets where it differs.

| Material | Files | Right first | Right, half or double first | Among the three | First beat right |
| --- | --- | --- | --- | --- | --- |
| Exact loops | 18 | 16 | 18 | 18 | 16 |
| Excerpts | 18 | 15 | 17 | 18 | 15 |
| Loops in 3/4 and 6/8 | 6 | 6 | 6 | 6 | 6 |
| Moving tempo | 4 | 3 (0) | 3 (0) | 3 (0) | 3 (0) |
| Sung melodies alone | 8 | 6 (0) | 8 (0) | 8 (0) | 5 (0) |

For a moving tempo, 48 of 49 beats lay within 70 ms in three files; the fourth locked onto 4/3 of the tempo. The voices read double the tempo first at 72 and 84 BPM, and three had the first beat half a beat off. That is why a person confirms the tempo. Loops of a length that holds whole bars both of three and of four beats read as 4/4.

The remaining first choices are drum and bass at half speed, except one single-bar break that was wrong. Every exact loop had its length in beats and its tempo within 0.01%. When louder or brighter attacks fall between the beats of an excerpt, the first beat can be half a beat off.

## Fit

47 generated cases of 20 s, over Poly Synth progressions in pop, minor and jazz harmony. They check that the method does what it says, not that it agrees with an ear.

| Material | Result |
| --- | --- |
| Melody in the key of the base | `fits`, no proposals, in all three styles |
| The same melody moved by -5 to +5 semitones, pop and minor | The way back is the first proposal in 19 of 20; pop moved by +5 reads as `fits` |
| The same over jazz chords | First in 8 of 10; +5 has it second and -5 reads as `fits` |
| Chord loops moved by 3 semitones | The way back is the only proposal, in all three styles |
| Moved by 6 semitones | An equivalent shift is proposed |
| Melody 35 cents flat | Correction of +34 cents |
| Noise | `not-assessable` |

`tests/unit/sample_fit.cpp` repeats the main cases and checks that the project stays unchanged, that applying takes one undo step and that a drum sound gets no proposals. `tests/integration/a_cappella.py` (CTest `a-cappella-workflow`) starts from a generated vocal at 92 BPM alone. Through the CLI it confirms the tempo, writes chords at 100 BPM in another key, asks for advice, applies it and renders: the vocal then `fits`, in time and on the bar.

## Phrases and cuts

Eight synthetic sung phrases with pauses of 200 ms to 1 s. Starts found were within 7 ms.

| Material | Found | Extra |
| --- | --- | --- |
| Clean | 8 of 8 | 0 |
| Noise at -40 dBFS | 8 of 8 | 3 |
| Reverberation of 1.2 s | 5 of 8 | 0 |

Reverberation hides pauses of 300 ms and less. On the six drum patterns, 115 of 116 hits had a cut within 30 ms and none was extra; half of them were within 3.3 ms, nearly always after the written time.

## Desktop

`KJ --verify-sample-ui` (CTest `sample-analysis-desktop-workflow`) analyzes a melody of two phrases, edits and applies the proposed cuts, moves an applied cut, matches a key and undoes each step. It then analyzes an audio item that moves from C to C# major, finds both sections, and sets the item's pitch with Match Key. In the Tempo panel it halves, doubles, taps, marks and confirms a tempo and undoes it. In the Fit panel it asks about a melody over chords a tone away, goes to a clash, applies the proposal in one step and undoes it. PASS on a Linux debug build under Xvfb. The click and **TRY** were not heard there, because that machine has no audio device.

## Not run

- Recorded voices with a reference transcription, which #154 asks for: NOT RUN, no such recordings are in the repository.
- Recorded vocals for tempo and fit, and agreement of the answers with an ear: NOT RUN.
- Owner listening: NOT RUN.
