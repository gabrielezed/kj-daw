# ADR-081 | Autosave as recovery copies outside the project

Status: proposed, implemented for [#196](https://github.com/gabrielezed/kj-daw/issues/196), PERSIST-002.

**Context.** KJ wrote a project only when someone saved it. A crash or a power cut lost everything since then, and a project that was never saved was lost entirely. [ADR-012](0012-recoverable-project-publication.md) protects only a save that has begun.

**Decision.**

- **A recovery copy, never the project file.** Autosave writes to `KJ/Autosave` in the user's local application data. `KJ_AUTOSAVES` chooses another folder. The project file, its revision, its undo history and the unsaved mark do not change, and the live session does not see it.
- **One folder per open document, held by a native lock.** A running KJ holds the lock, so another one can neither offer nor delete its copies. A folder that nobody holds belongs to a KJ that ended. No clean-exit flag is needed.
- **Each copy is complete and sealed.** It holds the project document, the name, the path and a mark of the project file, closed by a SHA-256. It is staged, flushed and moved into place, and three are kept. If the newest is damaged, the one before is used.
- **Audio is stored once.** Objects already beside the project are referenced. The others are written once into the folder of the copy, before the copy that names them.
- **Timing.** A copy is written one interval after the first change that the last copy does not have. The default is two minutes, and Settings > Projects offers OFF, 1, 2, 5 and 10. A copy is also started before a plug-in loads for the first time and when KJ asks whether to save. The first use of a plug-in does not wait for it.
- **Work on a worker.** The message thread takes only the immutable project. A failure is shown once and tried again after the interval.
- **Recovering is a choice.** At the next start KJ lists the unsaved work with name, time, age and file. The musician opens it, saves it as a new file, deletes it or decides later. Opened work becomes unsaved changes of its file. If the file is missing, held elsewhere or was read-only, it opens as a new project.
- **Cleaning up.** A save, a confirmed close without saving, or an undo back to the saved state removes the copies. Of processes that ended, KJ keeps ten documents and 4 GiB. The newest always stays.

**Alternatives.** Saving over the project would replace the musician's file without a choice. Copies beside the project fail for projects without a file and leave extra files in shared folders. Checkpoints ([ADR-032](0032-checkpoints-and-variants.md)) are named by people and need a saved project.

**Consequences.** Undo steps are not in a copy, because each one is a whole document. Changes that an original plug-in editor has not yet handed to KJ are not covered. If the project is moved after a crash, audio that was only referenced shows as missing until it is restored.

**Reconsider** storing undo steps, or an operation log, if whole documents become slow to write on large projects.

**Evidence.** `tests/unit/autosave.cpp`, `tests/integration/autosave_kill.py`, which kills a process while it writes, and `tests/desktop/OpeningVerification.cpp`. Power loss, a full disk on Windows and playback on hardware during a copy were not tested.
