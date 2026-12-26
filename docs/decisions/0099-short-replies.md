# ADR-099 | Short replies on request

Status: proposed, implemented for #228.

**Context.** Finding one compressor in a session of 15 tracks meant reading every parameter of every device. A commit of 400 notes returned 400 IDs. An agent pays for each character and loses its overview.

**Decision.**

- **New reads instead of changed ones.** `inserts` lists where every effect is: channel, slot, position, type, name, bypass and sources. It takes a channel and a text filter. `instruments` lists the instrument of every track with only the parameters that differ from their defaults. `routing`, `resources` and `devices` answer as before.
- **A short receipt when asked for.** `short` on `transaction.preview` and `transaction.commit`, and `--short` in the CLI, return the IDs of created objects by kind, the names of the batch, and only the number of notes.
- **Repeated choices once.** `kj_discover_operations` with `detail: "short"` sends a list of choices that several parameters share once in `choiceLists`, and each parameter names it in `choicesFrom`. The worker does this, so older desktops gain it too.

**Alternatives.** Shorter replies by default would break clients that read the IDs. A general field selection would make each client learn the shape of every reply first.

**Evidence.** `tests/unit/item_placement.cpp` finds one effect in under 4,000 characters among 15 tracks, and commits 418 notes in 19 sources with a receipt under 2,000. `TestShortDetailSharesChoices` checks the worker.
