# Sample notes accuracy

Evidence for [ADR-062](../decisions/0062-sample-notes.md), algorithm `sample-notes` version 1, December 23, 2026, Linux release build.

## In the test suite

`tests/unit/sample_notes.cpp` plays a generated melody of eight notes at 8, 44.1, 48 and 96 kHz: every note is found within 0.1 semitone and 50 ms at both ends. A vibrato of half a semitone each way stays one note. Four generated chords and noise report no notes.

## Rendered instruments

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

## Synthetic sung voice

Three melodies of 20 sung syllables from the Festival singing mode, compared by order because the synthesizer moves the timing: 19, 20 and 16 of 20 notes were found in order, among 27, 28 and 23 reported. The extra notes are glides and split syllables.

## Mixes and chords

Major, minor, seventh and power chords from piano, strings, organ, guitar and saw patches had at most 10% of clear pitch and list no notes. Drum loops and a full arrangement read `unclear`. One finished song with a strong lead read `single` at 62%, and its notes are not a transcription of the song.

## Not run

- Recorded voices with a reference transcription, which #154 asks for: NOT RUN, no such recordings are in the repository.
- Owner listening: NOT RUN.
