# ADR-063 | Confirmed tempo of a recording and advice on whether it fits

Status: proposed, implemented. The owner approved the specification on December 23, 2026. Owner listening is open.

**Context.** The owner extracts an a cappella with other software. An agent should then understand it through KJ and use it in a beat at another tempo, with no other file. [ADR-062](0062-sample-analysis.md) hears notes and keys, but a voice has no certain tempo, and nothing said whether an item suits what plays under it. The owner ruled out neural networks, importing the original song, and any verdict that binds the musician.

**Decision.**

- **Tempo is proposed by KJ and confirmed by a person.** `AudioAsset` holds an optional tempo: BPM in thousandths, the frame of the first beat of bar 1 and beats per bar. `assets.set-tempo` and `assets.clear-tempo` write it, with preview and shared undo. File format 23 stores it. A diff and a merge treat the three values as one field, so a merge never mixes two tempos. An analysis never writes it.
- **Proposals use classical signal processing.** Attacks are compared across bands with a maximum filter against vibrato, then autocorrelation and pulse trains rank the periods. Loop length, a BPM in the file name or `acid` chunk, and note starts of a voice decide between close candidates. A recording heard at half or double tempo still fits: the change of length follows the nearest of the three. When the tempo moves, the result gives its range and beats instead of one number.
- **A confirmed tempo gives positions.** Phrases and cuts carry bar and beat. A summary lists each phrase with its main notes per bar, in pages, so an agent reads a whole vocal in a small reply.
- **Every scale that holds the notes is listed**: the major and minor scales, their modes and the harmonic minors, with the share of sound inside, the notes outside and those never sung. A voice on five notes fits several scales, and that is useful, not an error.
- **Fit is advice.** `analysis.fit` renders the item alone and the other tracks, or chosen ones, from one revision. It compares tempo, tuning, semitone contacts, scales and partial roughness for 13 transpositions. The answer is `fits`, `some-clashes`, `many-clashes` or `not-assessable`, always with reasons that name notes, bars and tracks. At most three alternatives are given, and none when the item fits. Neither the job nor the project stores it. Applying is an ordinary edit of stretch, pitch and start.
- Stretch and start are part of the comparison only when somebody confirmed the tempo or passed one with the request.
- An instrument whose written notes sound as written declares it with the optional hint `InstrumentProvider::written_pitch`. Then fit reads the notes. Every other sound is analyzed from its render, so no instrument is named in shared code.
- The module `signal` holds the comparison and knows no project. `audio` prepares both sides. The desktop, CLI, live session and MCP call the same `fit_item`.

**Alternatives.** Neural beat, key and transcription models were rejected by the owner for their weight and licenses. Storing the tempo on the audio item would ask for it again for each piece of a cut vocal. Storing the advice would leave stale judgments in projects. A single score would hide why, and would read as a verdict.

**Consequences.** Older KJ versions refuse format 23 files. A voice alone still needs a person to confirm its tempo: the first proposal can be double the tempo or half a beat late. Chords with intended tension read as clashes. The weights are judgments tuned on synthetic material ([measurements](../verification/sample-analysis.md)).

**Reconsider** when owner listening disagrees with the answers, or recorded vocals show other failures.
