# ADR-051 Save and audio export requested by an agent

Status: proposed, implemented (issue [#78](https://github.com/gabrielezed/kj-daw/issues/78), API-004-EXPORT). [ADR-069](0069-allow-all-in-this-session.md) lets the musician waive the confirmation for one connected client.

## Context

An agent connected through the live session could write a whole project and render it in memory, but could not save it or export a WAV. The musician had to repeat both steps in the desktop. [The security model](../specifications/16-security-model.md) keeps file authority in the desktop: remote grants must not write to arbitrary paths, and `kj-mcp` has no filesystem access ([ADR-045](0045-native-mcp-worker.md)).

## Decision

**Permissions.** Two scopes, `project.save` and `audio.export`, each require `project.read`. No other scope and no legacy pairing implies them.

**Destination authority.** A client proposes a file name, never a path. KJ rejects separators, characters and device names that some supported platform cannot store, control characters, a leading or trailing space or dot, and names above 120 bytes. It appends `.kj` or `.wav`. The folder is the one of the open project, or a new folder for a project that was never saved ([ADR-094](0094-a-folder-for-each-new-project.md)).

| Method | Confirmation | Effect |
| --- | --- | --- |
| `project.save` | None beyond the granted scope | Saves the project over its own file, as Ctrl+S does. A project without a writable file of its own (new or read-only) fails with `destination_required`. One of an older format is saved in place ([ADR-086](0086-saving-older-projects-in-place.md)). |
| `project.save-as` | One per request | Saves to a new file, which becomes the open project. |
| `export.wav` | One per request | Exports stereo PCM16 of the whole arrangement, a tick range or a [named section](0052-named-sections.md) through the streamed exporter of the desktop. |
| `files.status`, `files.cancel` | None | Follow or cancel the caller's own request. |

**Confirmation.** The dialog shows the client label and PID, the file name, the folder and, for an export, the content. The musician allows the destination, chooses another one in the native dialog, or denies. Closing the native dialog leaves the request open. One confirmation of any kind (import, save or export) may be pending, for five minutes. Denial (`save_denied`, `export_denied`), `timeout` and `cancelled` change nothing and keep the grant.

**Collisions.** A proposed destination that exists, or whose companion folders exist, becomes `Name 2`, `Name 3` and so on before the dialog. KJ checks again when the musician allows it and fails with `conflict` if the name was taken meanwhile. Only the native dialog, with its own overwrite warning, can replace a file.

**Which revision.** Every request names a base revision. Save As fails with `conflict` when the working revision moved during the confirmation, because the file would not hold what the agent asked to save. An export keeps the immutable snapshot of its base, so the musician can go on editing.

**Recovery.** Saves use the recoverable writer of [ADR-012](0012-recoverable-project-publication.md) and exports the staged publication of the [local export](../engineering/production-export.md#destination-and-cancellation), so a failure or cancellation leaves no partial file at the destination. After a lost reply the client reads `session.describe` (`fileName`, `saveAsRequired`, `dirty`) or `files.status`. The last 16 outcomes of a session stay readable by the grant that asked.

**Lifetime.** Exports run as jobs: `pending`, `running` with stage and frames, then `completed`. The musician sees the usual progress row and can cancel there. Disconnecting, revoking or expiring the grant, or replacing the project, cancels its pending request and running export.

## Alternatives

- **Absolute paths with confirmation**, as for imports. A write can destroy data, and a long path is easy to approve by mistake. The agent does not need the folder.
- **Pre-approved folders.** Fewer dialogs, but a standing write permission needs its own management and revocation. It can be added later without changing these methods.
- **Confirming every Save.** The musician already chose the file. Saving again under an explicit scope matches the desktop, and undo history survives a save.

## Consequences

- An agent can finish the work: save a new project and deliver a WAV after one confirmation each.
- `kj-mcp` gains `kj_project_save`, `kj_project_save_as`, `kj_export_wav`, `kj_files_status` and `kj_files_cancel` and still has no filesystem authority.
- Results include the absolute path that the musician approved, so the agent can name it.
- Other formats (EXPORT-002) and exports of checkpoints are not covered. Separate tracks follow in [ADR-074](0074-separate-track-files.md).
