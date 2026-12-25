# ADR-093 | Roles and relations of tracks

Status: proposed, implemented for ROUTE-005 (#233). The owner asked for a knowledge graph in the project file on December 25, 2026.

**Context.** An agent that opens a multitrack session does not know which microphones recorded the same amplifier, which takes are alternatives and which are doubles. It guessed again in every session.

**Decision.**

- **The tracks are the skeleton.** `Guitar`, its takes and their microphones are parents and children ([ADR-091](0091-a-parent-track-carries-its-children.md)). Each track can state its role: instrument, take, microphone, direct input or room.
- **A relation joins two tracks** and adds what the project cannot derive: `alternative`, `double`, `same-source` or `bleed`, which has a direction. It holds who created it, a state and an optional note. Two tracks have at most one of each kind.
- **Rejected relations stay.** Adding one again fails and names the known one, so an agent does not repeat a proposal that the musician refused.
- **What can be derived is not stored.** Parents, outputs, sends, keys and recordings come from the tracks. `tracks.connections` returns them with the relations of one track, in one read.
- **Phase is a measurement, not a kind.** Delay and polarity belong to a pair with the same source or with bleed. `relations.measure` writes them, only when somebody asks. It compares the two recordings with a classical cross-correlation inside the transaction, as glue does ([ADR-038](0038-host-rendered-derived-media.md)), and saves a few numbers with the relation, no files. They describe the two recordings, so they stay true when items move. `heard` in the reads adds the places of the items and the polarity switches of the tracks.
- **The musician decides in one window.** Roles and Relations lists the proposals of the selected track, or of every track, and confirms, rejects, measures, adds and removes them with the public operations.
- **Mix judgments stay out.** "The guitar masks the vocal" stops being true at the next fader move.
- **Format 28** adds `role` and `relation` records. Removing a track removes its relations in the same undo step.

**Alternatives.** A file beside the project would miss undo, variants and Save As. A general graph of named nodes would hold anything, but nothing could validate it or keep it true.

**Limits of the measurement.** It searches 30 ms either way and at most the sample analysis limit. It gives one delay for the whole pair, so it does not follow a player who moves. Stretched, pitched and reversed items are refused. `clear` is false when the recordings hardly agree, or when a ringing sound matches almost as well with the other polarity: listen before acting on it. KJ never moves or inverts anything by itself.

**Consequences.** `author` is what the client says. It tells a proposal from a decision and is not a permission. An earlier KJ refuses format 28.

**Evidence.** `tests/unit/relations.cpp` relates two guitars with two takes of three microphones each, then saves, undoes, combines and removes tracks. It also measures generated drums with known delay, polarity and bleed. `tests/integration/headless.cmake` migrates `lantern-crossing-v27.kj` with identical audio.
