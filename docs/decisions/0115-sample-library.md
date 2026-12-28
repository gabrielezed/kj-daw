# ADR-115 | A sample library of the user

Status: proposed, first part implemented for [#249](https://github.com/gabrielezed/kj-daw/issues/249), LIBRARY-001. The owner decided where KJ keeps sounds, the permission of agents and what they may change.

**Context.** Audio could enter a project only file by file. The musician looked for sounds outside KJ, and an agent had to know an absolute path and wait for a confirmation each time. Sounds are often kept on several disks that are not always connected.

**Decision.**

- **Folders stay where they are.** The musician adds up to 32 folders. KJ reads the audio files in them and never changes, moves or removes one. The folder list is a setting of the user, never part of a project.
- **KJ has one folder of its own,** `KJ/Samples` beside the presets in the user's application data. It is the only place where KJ writes a sound. A removed sound moves to its `Removed` folder. `KJ_SAMPLES` chooses another place, and `KJ_LIBRARY` another place for the folder list and the index.
- **A sound is its content.** Its ID is the SHA-256 of the file. Copies are one sound, and a renamed or moved file keeps its ID.
- **The index is a cache.** A scan on a thread of the library reads new and changed files, by size and date. Deleting or damaging the index costs one scan. The sounds of a folder that is not connected stay listed as unavailable. Links are not followed, and files that exist only in cloud storage are counted but not downloaded.
- **Using a sound is an ordinary edit.** `assets.add-from-library` copies it into the project, in any transaction with preview, atomic commit and shared undo. The project then needs neither the file nor the library, so the format does not change. A file that changed since the scan is refused.
- **Agents have two permissions.** `library.read` covers every folder, also one added later, and is asked once, at connection. It lists sounds and allows `assets.add-from-library`, also inside scripts and render candidates. `library.add` keeps a recording of the project in KJ's own folder and corrects tags. Agents see the name of a folder and the path inside it, never where it is.
- **Agents cannot remove a sound or edit the folder list.** Both are [justified exceptions](../specifications/05-universal-api.md#full-api-coverage-invariant) to full coverage, because they change files and settings of the user outside the project. The CLI offers them to the musician.

**Alternatives.** Copying every added folder into KJ would double large collections. A confirmation for each sound would stop an agent that tries ten kicks. References from the project to the library would break when a disk is missing.

**Consequences.** File and folder names are written by others and reach agents, so they are data and never instructions. A sound is decoded when it is first used, on the message thread for a live edit: a long compressed file can stop the window for a moment. The headless client reads the facts of WAV files only, since the other decoders live in the desktop. A file may hold up to 512 MiB and the library 100,000 files.

**Reconsider** where a sound is decoded if owner tests show a visible stop, and the limits after a scan of a real collection.

**Evidence.** `tests/unit/sample_library.cpp`, the headless workflow, `tests/mcp/import_workflow.py` and the settings check in `tests/desktop/WorkspaceVerification.cpp`. [Detected tags](0116-detected-tags-of-library-sounds.md) came next. The Library tab plays, places and corrects the sounds. The class of a sound and presets that carry a sample follow.
