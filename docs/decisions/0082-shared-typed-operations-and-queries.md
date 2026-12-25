# ADR-082 | Typed operations, declared results and shared project reads

Status: implemented, SCRIPT-001 package S2, [#133](https://github.com/gabrielezed/kj-daw/issues/133). Closes L1 to L4 of the [specification](../specifications/12-scripting-runtime.md#6-gaps-in-the-host).

**Context.** Operations could only be read from text records. Most project reads lived in the desktop gateway and built JUCE values. A client could not tell which created ID was the one it wanted, and could only see its own edits after a commit. A script needs all four.

**Decision.**

- **One registry entry, two readers.** Each operation reads its declared fields from a text record or from typed values (`kj::Value`). Both build the same command, so a rule cannot differ between them. A number without a unit is in the unit of its parameter, in a device value and in an operation argument.
- **`creates`.** An operation names the kind of entity whose ID is its main result, and discovery publishes it. The first created ID of that kind is the result. `clips.split` therefore lists the new clip first.
- **`Candidate`.** A private copy that applies one command at a time and can be read in between. A command that fails leaves it unchanged. Its recorded commands, committed on the same base, give the same project and the same IDs, so there is no second way to change a project.
- **`BatchLimits`.** The caller sets how many commands and created entities a transaction may hold. Text batches keep 1,024 and live clients 64.
- **One query module.** `kj/queries.hpp` in `api` answers every project query from a project and the loaded devices. The live gateway pages its rows, `kj-headless query` prints them and scripts will read them whole. IDs and exact counts are unsigned values: JSON clients get them as text, as before.

**Alternatives.** Writing text records from Lua keeps one reader, but brings back the 1,024-byte record and the 128-note list. A separate typed API for scripts would drift from the registry.

**Consequences.** Editing a parameter and removing the instrument in one batch now works: the rules at the end of a batch skip an audio-only track. A device whose parameters disagree in the middle of a candidate is shown as it is, and a check or a commit refuses it. A failed command replays the earlier ones, which is slow for a script that fails thousands of times. The time limit bounds it.

**Evidence.** `tests/unit/discovery_ranges.cpp` runs every operation through both readers and through a candidate, and reads every query. During development 1,726 replies of the old gateway code and of the new module, over all list queries, page ranges and errors of one fixture, were compared and were identical.
