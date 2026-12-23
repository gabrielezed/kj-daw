# ADR-062 | Notes of a recorded sample

Status: proposed, implemented for step 1 of [#154](https://github.com/gabrielezed/kj-daw/issues/154). The owner asked for the work to start on December 23, 2026. Owner listening is open.

**Context.** An agent built a track around a voice whose notes it did not know. `detect-root` gives one stable pitch and belongs to the Sampler. Later steps of #154 (key, phrase cuts, tempo, key maps) need a list of notes over time first, for audio items as well as instruments.

**Decision.**

- The analysis takes the samples of an audio asset, or a frame range of it, and knows nothing about instruments or tracks. It lives in `modules/audio/sample_notes.cpp`, not in a provider, so every client shares it.
- It covers one voice or instrument at a time, from 40 to 2,100 Hz. Pitch candidates come from YIN every 10 ms. A Viterbi path chooses among them, and a second path groups the pitch curve into notes, so a vibrato or a glide does not split a note.
- The result covers the range with contiguous segments: `note`, `unpitched` or `silent`. A note has its nearest MIDI number, cents, median frequency and confidence. `tuningCents` is the offset the notes share.
- When less than half of the sounding time has one clear pitch, `texture` is `unclear` and no notes are listed. Chords repeat at a period far below their notes, so a pitch without energy of its own is refused.
- It runs as an analysis job from a project revision, on the existing audio worker, with cancellation, a 300-second range limit and 2,048 segments. The live method is `analysis.notes`; it needs `audio.analyze` but not `audio.render`, because it reads what was recorded. Status, result, cancel and release are the existing analysis ones.
- Nothing is stored in the project. The result names its algorithm and version.

**Alternatives.** A Sampler operation would hide it from audio items, and [ADR-036](0036-provider-semantic-operations.md) results are a few fixed fields, not a list. A listening analyzer ([ADR-040](0040-listening-analysis.md)) measures a render, with its effects and its 120-second limit. A neural transcriber handles chords, but adds a model, its license and a runtime to every build.

**Consequences.** A full mix that one part dominates can still read as `single`, because half of its time does have one clear pitch. Discovery, the MCP tool and the agent skill say so. Slow attacks and ringing notes blur starts and short notes ([measurements](../verification/sample-notes.md)). The desktop does not show the notes yet.

**Reconsider** when recorded voices with a reference transcription show where it fails, or when chords become a requirement.
