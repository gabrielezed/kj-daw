# ADR-062 | Musical analysis of a sample

Status: proposed, implemented for [#154](https://github.com/gabrielezed/kj-daw/issues/154). The owner asked for the work to start on December 23, 2026. Owner listening is open.

**Context.** An agent built a track around a voice whose notes it did not know. `detect-root` gives one stable pitch and belongs to the Sampler. Building around a sample needs its notes, likely keys, phrases and tempo, for audio items as well as instruments, and a way to act on them.

**Decision.**

- One analysis takes the samples of an audio asset, or a frame range of it, and knows nothing about instruments, tracks or projects. It lives in the module `modules/signal`, which depends only on `foundation`. Audio jobs, the headless CLI, the desktop and providers share it.
- **Notes** cover one voice or instrument at a time, 40 to 2,100 Hz. YIN proposes pitches every 10 ms, a Viterbi path chooses among them and a second one groups them into notes, so a vibrato does not split a note. When less than half of the sounding time has one clear pitch, no notes are listed.
- **Keys** are candidates, never a verdict. Pitch classes weighted by duration are correlated with Temperley's major and minor profiles. For a single voice, the owner asked on December 23, 2026 for an analysis over time: the notes on which phrases, long notes and the ending rest add to the score. The six best are returned, with `ambiguous` when the second is close. Noise and drums have none.
- **Key sections** come from a Viterbi path over the 24 keys with a price for each change, so a borrowed note does not split a song. The shortest is 5 seconds.
- The analysis is one engine with several entries, not a Sampler feature. Audio items reach it in Item Properties, so an a cappella track needs no instrument.
- **Cuts** start each phrase after a pause (strength 50 to 100) and each note or attack inside it (below 50). A cut lies on a zero crossing just before the sound begins.
- **Tempo** gives up to three candidates with confidence, first beat, and the length in beats when the range is a loop of whole bars. A tempo at half or double speed is a normal alternative.
- It runs as one analysis job from a project revision on the existing audio worker, with cancellation and limits. The live method is `analysis.asset`; it needs `audio.analyze` but not `audio.render`. Nothing is stored in the project. The result names its algorithm and version.
- The Sampler acts on it through [declared operations](0036-provider-semantic-operations.md): `slice-phrases`, `add-marker`, `remove-marker`, `join-slices`, the query `suggest-transpose` and `match-key`. Slices already play on consecutive keys, so cuts are a key map.
- Two optional provider hints let the generic desktop editor offer this without naming a provider. `SourceDivisions` reads divisions as fractions of a bound source and turns a new set into public operations. `DeviceOperation::offered` marks a mutation, with only choice arguments, that editors show as a button.

**Alternatives.** A Sampler operation for everything would hide it from audio items, and operation results are a few fixed fields, not lists. A listening analyzer ([ADR-040](0040-listening-analysis.md)) measures a render, with its effects and its 120-second limit. A neural transcriber handles chords, but adds a model, its license and a runtime to every build.

**Consequences.** A full mix that one part dominates can still read as `single`. A bare melody often fits several keys. Pauses filled by reverberation do not separate phrases. Outside loops, bright attacks between the beats can move the first beat by half a beat. The [measurements](../verification/sample-analysis.md) publish these failures.

**Reconsider** when recorded voices with a reference transcription show where it fails, or when notes inside chords become a requirement.
