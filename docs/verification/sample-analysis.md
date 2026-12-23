# Sample analysis accuracy

Evidence for [ADR-062](../decisions/0062-sample-analysis.md), algorithm `sample-analysis` version 1, December 23, 2026, Linux release build.

## In the test suite

`tests/unit/sample_analysis.cpp` plays a generated melody of eight notes at 8, 44.1, 48 and 96 kHz: every note is found within 0.1 semitone and 50 ms at both ends. A vibrato of half a semitone each way stays one note. Four generated chords and noise report no notes. The same file checks known keys, an ambiguous fifth, phrase cuts, loops at 92, 120 and 140 BPM, limits and cancellation.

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

Ten known tunes (five major, five minor) in random keys, rendered with piano, organ, violin, flute, choir, bass, strings and a saw lead.

| Material | Files | Right key first | In the first two | In the first three | Wrong first without `ambiguous` |
| --- | --- | --- | --- | --- | --- |
| Melody alone | 80 | 69% | 83% | 91% | 7.5% |
| Melody with four chords | 60 | 97% | 100% | 100% | 0% |

`ambiguous` was set for 50% of the melodies and 12% of the harmonized ones. Every wrong major tune was heard in the key a fifth above. Minor tunes were mostly heard there or in a relative major, and the Dorian "Drunken Sailor" fits neither profile well. White noise and three drum loops report no key.

## Tempo

Six drum patterns (rock, house, hip hop, drum and bass, trap, break) of one, two and four bars at 80 to 178 BPM. Eighteen are exact loops. Eighteen start 0.37 s into the pattern with 4 ms of random timing.

| Material | Files | Within 1% first | Right, half or double first | Among the three |
| --- | --- | --- | --- | --- |
| Exact loops | 18 | 16 | 18 | 18 |
| Excerpts | 18 | 16 | 17 | 17 |

The remaining first choices are drum and bass at half speed, except one single-bar break that was wrong. Every exact loop had its length in beats and its tempo within 0.01%. When louder or brighter attacks fall between the beats of an excerpt, the first beat can be half a beat off.

## Phrases and cuts

Eight synthetic sung phrases with pauses of 200 ms to 1 s. Starts found were within 7 ms.

| Material | Found | Extra |
| --- | --- | --- |
| Clean | 8 of 8 | 0 |
| Noise at -40 dBFS | 8 of 8 | 3 |
| Reverberation of 1.2 s | 5 of 8 | 0 |

Reverberation hides pauses of 300 ms and less. On the six drum patterns, 115 of 116 hits had a cut within 30 ms and none was extra; half of them were within 3.3 ms, nearly always after the written time.

## Desktop

`KJ --verify-sample-ui` (CTest `sample-analysis-desktop-workflow`) analyzes a melody of two phrases, edits and applies the proposed cuts, moves an applied cut, matches a key and undoes each step. PASS on a Linux debug build under Xvfb.

## Not run

- Recorded voices with a reference transcription, which #154 asks for: NOT RUN, no such recordings are in the repository.
- Owner listening: NOT RUN.
