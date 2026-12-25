# ADR-086 | Save an older project to its own file and keep the original

Status: proposed, implemented, PERSIST-003.

**Context.** Save on a project of an earlier format opened Save As, so that the original survived. The format changes often, sometimes daily, so after an update every existing project asked for a new name, and work on one song spread over several files. `project.save` failed for agents in the same case.

**Decision.**

- **Save writes the project's own file**, whatever format it was opened from. Only a project without a file, or a read-only one, asks for a destination.
- **The original stays.** Before the first save in the new format, KJ copies the exact bytes to `NAME.kj.format-N.bak` beside the project, where N is the old format. The copy is staged, flushed and moved into place before the save begins. If it cannot be written, the save fails and the project file does not change.
- **Nothing is replaced.** An identical copy, left by an interrupted save, is used again. A different file with that name stays, and the copy becomes `NAME.kj.format-N-2.bak`.
- **Once per upgrade.** Later saves find the current format and make no copy. Opening alone writes no copy.
- **The headless CLI still refuses** to write over an older file. Its commands name an output, and `migrate` writes a new one. Callers of `ProjectStorage::save` choose the copy explicitly.

**Alternatives.** Overwriting without a copy would leave no way back to an earlier KJ. A question at each first save interrupts the shortcut that should be the quickest. A copy named `.kj` would look like a second project, without its audio folder.

**Consequences.** To return to the original, use it under the project's own name, so that it finds the same `.kj-assets` folder, with a KJ that reads that format. KJ does not delete these copies. They hold the project document, not audio.

**Evidence.** `tests/unit/output_name.cpp` and the project files check in `tests/desktop/WorkspaceVerification.cpp`.
