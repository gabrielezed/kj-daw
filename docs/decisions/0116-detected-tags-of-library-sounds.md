# ADR-116 | Detected tags of library sounds

Status: proposed, implemented for `kind`, `sound`, `class`, `root`, `key` and `tempo`, [#249](https://github.com/gabrielezed/kj-daw/issues/249), LIBRARY-001. The owner decided that agents with `library.add` may correct tags.

**Context.** A collection of sounds is searched by what the sounds are, and their names often do not say it. [Sample analysis](0062-sample-analysis.md) knows notes, keys and tempo, but answers with candidates and scores for one recording. A search needs one value and the chance that it is right.

**Decision.**

- **`kj_signal` decides the tags.** `tag_sound` turns one analysis into at most one value for each of `kind` (one-shot, loop, phrase), `sound` (percussive, tonal, noise), `class` (kick, snare, clap, hat, cymbal, tom, percussion, drums, bass, voice, instrument, effect), `root`, `key` and `tempo`. `persistence` now depends on `signal`, which itself depends only on `foundation`.
- **A confidence is a measured chance,** not a score. The values come from generated sounds with known answers, and [Sound tags](../verification/sound-tags.md) publishes the results on others. Without good evidence the tag stays empty. A key can carry a second one that is about as likely, and its confidence then covers both.
- **`sound` and `class` are two levels of one answer.** They rest on written rules over measured features: how fast the sound rises and falls, where its spectrum lies, how much of it is noise and whether it holds a note. `sound` usually holds where the class stays empty. Only a name or a person says `effect`, because risers and atmospheres share no measurable trait.
- **A named class comes with a doubt.** `Kick 01` or a folder `Kicks` gives the class at 95% when the audio agrees, 80% when it cannot tell and 50% when it disagrees.
- **A name is evidence.** `loop`, `one shot`, `92bpm` or `F#min` in the name, or in a folder inside the library folder, gives that tag with origin `name`. A tempo counts only where the audio agrees.
- **The musician is right.** A correction has origin `musician` and no confidence, and `none` says that a sound has no such thing. When a person sets the class, `sound` follows it. It is kept by the SHA-256 of the sound in a file of its own, so it survives new analyses, new names and removed folders. KJ never writes over a file of corrections that it cannot read.
- **Detected tags are a cache with a version.** They live in their own file. A new version of the rules analyzes the sounds again.
- **One sound at a time.** The thread of the library analyzes after each scan and gives way to a new scan. Recordings over ten minutes stay listed with the reason. The CLI analyzes only when asked, with `library-analyze`.
- **Filters are words of the search:** `class:kick root:36`, `kind:one-shot sound:tonal`, `kind:loop key:Am transpose:2 tempo:85-95 confidence:80`. The CLI, live clients, MCP, scripts and the desktop share one syntax. A key also finds its relative, and `transpose` returns the shift. A tempo also finds its half and double. An unknown tag leaves a sound out, and the reply counts these in `unknown`.

- **The desktop shows how sure KJ is.** The Library tab dims what is under 80% and gives the percentage in a tooltip. A drag hands over the file itself, so every place that takes an audio file takes a library sound.

**Alternatives.** A trained classifier needs a data set with a license that KJ can ship, and explains little. Without one, the rules answer less often: they name a class for about 6 sounds in 10. Separate parameters for each filter would repeat in five clients. Scores shown as confidence would look exact and mislead.

**Consequences.** The confidences hold for sounds like the measured ones. Sung voices were never measured. The tag of a name is read once, with the audio: renaming a file does not change it until a new analysis.

**Reconsider** the rules and confidences after a real collection of the owner, and a trained classifier if the class stays empty too often there.

**Evidence.** `tests/unit/sound_tags.cpp`, `tests/unit/sample_library.cpp`, the headless workflow `tests/mcp/import_workflow.py` and the library check in `tests/desktop/WorkspaceVerification.cpp`.
