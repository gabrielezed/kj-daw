# Sound tag accuracy

Evidence for [ADR-116](../decisions/0116-detected-tags-of-library-sounds.md), December 28, 2026, `sound_tags_version` 1, optimized Linux build.

## Sounds

Five sets of 316 generated sounds with known answers, each from its own random seed. Three sets (948 sounds) chose the rules and the confidences. The two others (632 sounds) played no part, and the tables show only them.

- Single notes and chords of 23 FluidR3 instruments, rendered with FluidSynth, detuned by up to 45 cents. No guitars.
- The 47 General MIDI percussion sounds, detuned by up to three semitones.
- Drum loops of 1 to 4 bars in six styles from 70 to 178 BPM, and the same patterns cut at other lengths.
- Melodies, melodies with chords, and both with drums, 1 to 8 bars at 70 to 150 BPM in random keys, as loops and cut.
- Noise, glides and tuned kicks with a falling pitch.

File names gave no hints. A tempo is right within 2%, a root within 0.6 semitones, and a key when it or its `second` is the played one.

## Results by confidence

| Tag | Confidence | Sounds | Right | Errors |
| --- | --- | --- | --- | --- |
| kind | 95 | 269 | 100% | |
| kind | 92 | 142 | 98% | Phrases that happen to last whole bars |
| kind | 90 | 40 | 95% | Slow melodies read as one-shots |
| kind | 85 | 25 | 88% | Loops read as phrases |
| kind | 80 | 34 | 100% | Glides, too easy a test to claim more |
| kind | 65 | 35 | 74% | Loops read as phrases |
| root | 95 | 190 | 97% | Organs, whose lowest pipe sounds an octave or two below the key |
| key | 95 | 24 | 96% | |
| key | 70 | 89 | 69% | 18 relative keys and 8 a fifth away. Two are drums without a key |
| tempo | 95 | 80 | 96% | Half or double |
| tempo | 90 | 11 | 91% | |
| tempo | 50 | 62 | 52% | All others are half or double |

## Without a value

| Tag | Unknown although it exists | Rightly none |
| --- | --- | --- |
| kind | 78 | |
| root | 18 | 330 |
| key | 49 | 122 |
| tempo | 87 | |

No noise, glide or chord received a root, and no noise a key.

## Limits

NOT RUN: real sample packs, sung or spoken voices, field recordings, music from several producers. The soundfont instruments are cleaner than most recordings, so expect lower accuracy there. Hints in names are unit tested, and their confidence of 95 is a choice and not a measurement. Whether a confidence shows the truth for a real collection is for the owner to judge.
