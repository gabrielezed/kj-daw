# Recoverable project publication

A writable workspace owns the native `writer` handle inside the sibling `PROJECT.kj-recovery` directory. Headless writes and explicit recovery acquire the same handle. An empty writer file remains when the handle is released. Process exit releases ownership. Ordinary headless reads use only the last published file and never clean recovery files.

| State | Evidence and recovery |
| --- | --- |
| Prepare | Acquire the writer and validate the published document or confirm absence. Save checks the current byte fingerprint against the version opened under the writer. Install a flushed, versioned intent tied to the writer file identity and previous byte fingerprint. |
| Stage | Write the bounded candidate and close the stream. Read it back through the normal format decoder and model validation, fingerprint the exact bytes, and flush the file. An intent with the unchanged base and no ready record permits cleanup of the incomplete candidate. |
| Ready | Install a flushed ready record containing the intent and candidate fingerprint. With the unchanged previous file and matching, valid candidate, the owner can publish it, keep the saved version, or save the candidate separately. If this was a first save, recovery can publish the candidate to its intended path. |
| Publish | Recheck the journal and both files. Move the candidate to the project path on the same volume. A ready record with no candidate confirms publication only when the target decodes and matches the candidate fingerprint. |
| Confirm and clean | Check the published result before changing workspace save state. Remove intent and then ready so that interrupted cleanup remains replayable. Keeping the old file removes ready first, which withdraws publication eligibility before deleting staging. |
| Inconsistent | Malformed markers, a wrong writer identity, corrupt or missing payload, changed base, unexpected entry, redirect or aliased file stops recovery. Preserve evidence. The desktop can offer the readable saved file in read-only mode. |

Marker records use a separate `KJ-SAVE 1` signature, bounded text, the filesystem identity of the writer file and byte-length/FNV-1a fingerprints. Fingerprints detect accidental mismatch in a trusted directory. A torn initial metadata write can require read-only opening and manual evidence preservation. Recovery never searches other folders for candidate files. The directory retains only its writer file after successful cleanup. Keep the sidecar with any interrupted project and avoid moving it while a writer is active.

Windows canonicalizes the parent directory and expands an existing short file name. Writable project files and recovery records must be regular files with one name, which excludes file symlinks, reparse points and hard links. Windows sharing exclusions coordinate writers and `FlushFileBuffers` flushes staged content and metadata records. Same-volume publication uses `MoveFileExW` with `MOVEFILE_WRITE_THROUGH`. Win32 provides no portable unprivileged directory fsync, and the API's explicit copy-and-delete flush guarantee does not establish a general rename power-loss guarantee. POSIX uses `flock`, file and directory `fsync`, and same-volume rename.

Process termination on local Windows NTFS has separate [verification](../verification/windows-project-recovery.md). OS crash, sudden power loss, remote and unusual filesystems, and hostile or uncooperative concurrent directory changes are outside that verification. The byte comparison detects external changes through the pre-publication check. An external program that ignores the writer can still race the native move. Publication errors after admission preserve recovery evidence and report when the outcome could not be confirmed.

The desktop asks before opening a file read-only, keeps edits in memory after a failed save, and requires Save As to publish a read-only workspace. **File → Recover Project** accepts the sidecar folder when the project file is absent after an interrupted first save. **Preserve Both** saves the recovered candidate to a new file before withdrawing it from the original journal.

Headless recovery acquires a writer even for `recover PROJECT status`, which also performs safe cleanup. `recover PROJECT publish` promotes a ready candidate, `recover PROJECT keep-saved` discards it when a valid saved version exists, and `recover PROJECT copy NEW_OUTPUT` preserves it in a new file before a separate choice for the original.

## Unsaved work

Autosave is separate from this journal ([ADR-081](../decisions/0081-autosave.md)). It keeps copies of unsaved work in `KJ/Autosave` of the user's local application data and never writes beside or over a project. `list-autosaves` prints the ID, the time in milliseconds, the name and the path of each document left by a KJ that ended, and `changed` when the project file is no longer the one the copy was based on. `recover-autosave ID NEW_OUTPUT` saves it as a new project and keeps the copy. `discard-autosave ID` removes it.

Native API references are [FlushFileBuffers](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-flushfilebuffers), [MoveFileExW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw) and [CreateFileW](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew).
