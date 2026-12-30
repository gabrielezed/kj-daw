# ADR-132: Scripts that listen and scripts that stay

Status: in development under SCRIPT-001 (#133). It adds packages S6 and S7 of the [specification](../specifications/12-scripting-runtime.md). On December 30, 2026 the owner asked to complete both, and decided that a project keeps a script only on request: a throwaway program leaves nothing behind, while a randomizer or a generator can stay for the next time.

## Context

A script could write a mix but not hear it. An agent had to preview, render, measure and send another program for each step of a search. A useful generator lived only in the conversation that wrote it.

## Decision: listening

- **`kj.render`, `kj.analyze` and `kj.analyze_tracks` work on the candidate**, with everything the script has changed so far. They use the renderer and the analyzers of every other client, so the numbers are the same.
- **The audio stays in KJ.** A script gets numbers and tables, never samples. `kj.render` returns a number for a later `kj.analyze{ render = ..., compare = ... }`. `kj.analyze` without a render measures while it plays and keeps nothing, so the length of the song does not matter.
- **Listening has its own time.** The program keeps its limits. The renders of a run together get five more minutes, and Stop reaches into a render. A run makes at most 16 renders and keeps 96 MB of audio, where new renders push out the oldest.
- **The scopes are those of the audio tools**: `audio.render` to render, `audio.analyze` to measure. A run that only reads can listen, because listening changes nothing.
- The specification planned ordinary audio jobs that suspend the script. The work runs on the thread of the run instead. It needs no job of the client, works the same from the command line, and still leaves the control thread and playback alone.

## Decision: saved scripts

- **Saving is a choice of each run.** `save` gives a name, and without it nothing is kept. The script joins the edit it made, so one Undo removes both. The same name replaces the earlier program and keeps its ID.
- **A saved script is an entity of the project**: name, source, arguments, seed, runtime version and what its last saved run made. It has the ordinary operations (`scripts.add`, `scripts.rename`, `scripts.set-source` and others), so agents and the command line can also store one without running it.
- **`saved` runs a script by name** with its arguments and seed, unless the caller gives others.
- **What a run made is a range of IDs.** KJ gives IDs in order and never uses one twice, so two pairs of numbers name thousands of notes. Moving, editing or deleting this material needs no bookkeeping, and it opens without the runtime.
- **`require("Name")` loads another script of the project as a module**, once for each run. It reads the candidate and never a file. A module returns a table of functions, which cannot leave a run, so it is stored with `scripts.add`.
- **A script of another Lua version stays in the file and is refused** with a clear message.

Limits: 64 scripts, 64 KiB of source and 4 KiB of arguments each, 1 MiB together.

## Consequences

- Project format 38. Projects without scripts change only in the header.
- A script never runs by itself: not on opening, not on playback, not after an edit.
- A source longer than one record of a live batch is sent with `scripts.append-source`, or comes with the run that saves it.
- Combination of two edits takes scripts like other entities, without the list of what they made, because the other project has other IDs.
- A run can stay active for up to seven minutes when it listens, and other scripts wait that long. The musician can stop it.

## Not included

Packages with manifests and distribution belong to SDK-001. The desktop has no list of saved scripts: whether one appears there is a separate choice of the owner.
