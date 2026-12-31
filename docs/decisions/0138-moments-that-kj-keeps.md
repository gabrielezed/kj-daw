# ADR-138: Moments that KJ keeps by itself

- **Status:** Proposed, in development for VARIANT-003 (#284 A)
- **Scope:** When a state enters the history without a name, and when it leaves

## Context

The history holds what somebody named, and what KJ kept before a switch. Someone who saves and never names anything has nothing to go back to after the undo steps are gone. The [specification](../specifications/19-variants-and-history.md#history) asks for moments that need no action, and the [compact store](0119-compact-history.md) makes them small enough.

## Decision

1. **KJ keeps the music at each save, before a switch, before the first change of a client after its access is granted, and ten minutes after the first change that no moment holds.** The music that a file had when it was opened comes first, when the history does not hold it. Equal music makes no moment.
2. **Closing without saving leaves no trace.** The moments of an agent and of the ten minutes stay in memory, at most the latest 24, until a save, a name or a change of the song's variant stores them. Until then nothing of them reaches the disk, also no recording. The owner asked for this. **Versions** lists them as "Not saved yet", and `context` of the live history as `waitingMoments`.
3. **A moment is a checkpoint with a reason.** The record adds `kept` and its first line reads `KJ-CHECKPOINT 2`. Named checkpoints keep their form, so an earlier KJ still reads a history without moments. It refuses one with them and changes nothing; the song itself opens.
4. **A name always makes a checkpoint of its own**, also when a moment holds the same music. It takes a small record and no second document. Lists show the name alone.
5. **Work on an older version gets a line of its own.** Its moments follow the version that was opened and move no variant. The present of the variant stays where it was, and a new variant goes on from the end of that line.
6. **Age thins out moments**: all stay for a day, then the last one of each hour for a week, then the last one of each day, in UTC. A named state, the head of a variant and the end of a line always stay. A moment goes only when the next one on its line falls in the same hour or day, so each line keeps its own. The record remains, so ancestry stays whole. The document goes when KJ next rewrites the file.
7. **A moment never stops the work.** When it cannot be written, the save still counts and KJ says so once. Moments wait while the musician records or holds the mouse. They do not read stored recordings again, because opening verifies them.
8. **Live clients need no checkpoint before `create`, `select` and `open`.** KJ keeps the working music, as on the desktop. The refusal `checkpoint_required` is gone. `checkpoints` tells `kept` and `thinned` for each entry, and a checkpoint made by a client carries its name as author.

## Consequences

- A change of the song's variant, a new one, or going back stores the unsaved work, as before, because undo and the other variant need it. It stays also when the project is then closed without saving.
- After a crash the moments that waited are lost. Autosave still recovers the latest state.
- `kj-headless` keeps a moment before `restore-version` and none for `apply`, because a program that edits files decides about their history itself.
- The limit of 4,096 counts entries that still hold music. A history has at most 65,536 records.
- KJ writes moments on the thread of the interface, those that waited at the next save. Measured on Linux with a release build: 9 ms for a project of 101 kB with 4,000 notes, 85 ms for one of 1.1 MB with 40,000. Playback does not wait for it. A project with many megabytes of plug-in settings would hold the window for longer, and then the work belongs on a worker.

## Alternatives considered

- **One line for everything, as before.** Ten minutes on an older version would have become the present of the variant.
- **Keep a moment on closing without a save**, as the specification first said. It is storage that nobody asked for, after a clear answer.
- **Keep every moment.** The music costs little, but a list of thousands is no help in finding one.
- **Thin by time alone, without the lines.** A variant would lose its only moment of a day because another one had a later one.
- **Moments at every edit.** Undo does this already.
