# ADR-093 | Roles and relations of tracks

Status: proposed, implemented in part for ROUTE-005 (#233). The owner asked for a knowledge graph in the project file on December 25, 2026.

**Context.** An agent that opens a multitrack session does not know which microphones recorded the same amplifier, which takes are alternatives and which are doubles. It guessed again in every session.

**Decision.**

- **The tracks are the skeleton.** `Guitar`, its takes and their microphones are parents and children ([ADR-091](0091-a-parent-track-carries-its-children.md)). Each track can state its role: instrument, take, microphone, direct input or room.
- **A relation joins two tracks** and adds what the project cannot derive: `alternative`, `double`, `same-source` or `bleed`, which has a direction. It holds who created it, a state and an optional note. Two tracks have at most one of each kind.
- **Rejected relations stay.** Adding one again fails and names the known one, so an agent does not repeat a proposal that the musician refused.
- **What can be derived is not stored.** Parents, outputs, sends, keys and recordings come from the tracks. `tracks.connections` returns them with the relations of one track, in one read.
- **Phase is a measurement, not a kind.** Delay and polarity belong to a pair with the same source or with bleed. A KJ analysis will write them, on request only. Until then a relation holds no numbers.
- **Mix judgments stay out.** "The guitar masks the vocal" stops being true at the next fader move.
- **Format 28** adds `role` and `relation` records. Removing a track removes its relations in the same undo step.

**Alternatives.** A file beside the project would miss undo, variants and Save As. A general graph of named nodes would hold anything, but nothing could validate it or keep it true.

**Consequences.** `author` is what the client says. It tells a proposal from a decision and is not a permission. An earlier KJ refuses format 28.

**Evidence.** `tests/unit/relations.cpp` relates two guitars with two takes of three microphones each, then saves, undoes, combines and removes tracks. `tests/integration/headless.cmake` migrates `lantern-crossing-v27.kj` with identical audio.
