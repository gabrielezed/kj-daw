# Sound tag accuracy

Evidence for [ADR-116](../decisions/0116-detected-tags-of-library-sounds.md), December 28, 2026, `sound_tags_version` 2, optimized Linux build. The rules of kind, root, key and tempo are those of version 1.

## Sounds for kind, root, key and tempo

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

## Sound and class

These two were measured mostly on recordings, with the class taken from the names in each collection. The audio came from packages of the Ubuntu archive and stayed outside the repository.

- **Chose the rules, 1,476 sounds:** Hydrogen drum kits, Sonic Pi samples, the FluidR3 and TimGM6mb soundfonts, spoken words from Asterisk (English) and KTuberling, noise and glides.
- **Checked them and set the confidences, 743 sounds:** the MuseScore soundfont, LMMS samples, the GMRock and TR-808 kits of Hydrogen, 62 factory sounds of Drum, spoken Italian from Asterisk and ten languages from KLettres.
- **The tables below, 600 sounds that played no part:** the Csound soundfont (415), two AVL drum kits (93), spoken French and Russian from Asterisk and four other languages from KLettres (92). They were run once, after the rules were final.

| Tag | Confidence | Sounds | Right | Errors |
| --- | --- | --- | --- | --- |
| sound | 95 | 407 | 99% | |
| sound | 90 | 16 | 100% | |
| sound | 85 | 36 | 86% | Muted low instruments read as drums |
| class | 95 | 204 | 96% | 6 spoken words read as instruments |
| class | 90 | 28 | 100% | |
| class | 85 | 44 | 91% | |
| class | 80 | 43 | 88% | |
| class | 75 | 1 | 0% | One bass read as a long kick. 80% of 30 in the second group |
| class | 70 | 23 | 65% | Low notes of other instruments read as bass |

| Class | Sounds | Named | Right when named | Confused with |
| --- | --- | --- | --- | --- |
| kick | 15 | 12 | 12 | |
| snare | 16 | 8 | 7 | percussion |
| clap | 8 | 7 | 7 | |
| hat | 24 | 13 | 13 | |
| cymbal | 54 | 36 | 34 | percussion, instrument |
| tom | 48 | 20 | 18 | cymbal, hat |
| percussion | 37 | 15 | 13 | hat, instrument |
| drums | 72 | 56 | 56 | |
| bass | 40 | 25 | 24 | kick |
| voice | 92 | 44 | 38 | instrument |
| instrument | 148 | 107 | 95 | bass 9, percussion 2, tom 1 |

A class was named for 343 of the 554 sounds that have one, and 317 (92%) of these were right. No noise, glide or mix of drums and chords received a class. In the second group, open hats read as cymbals were the most common error (15 of 163 hats over both groups).

## Limits

NOT RUN: commercial sample packs, sung voices, field recordings, music from several producers. Voices were spoken words only. The soundfont instruments are cleaner than most recordings, so expect lower accuracy there. Hints in names are unit tested, and their confidence of 95 is a choice and not a measurement. Whether a confidence shows the truth for a real collection is for the owner to judge.
