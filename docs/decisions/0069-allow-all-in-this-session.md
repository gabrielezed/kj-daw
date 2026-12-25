# ADR-069 | Allow All in This Session

Status: proposed, implemented for [#179](https://github.com/gabrielezed/kj-daw/issues/179).

**Context.** Every import, Save As and export asked for its own answer ([ADR-046](0046-authorized-audio-asset-import.md), [ADR-051](0051-agent-save-and-export.md)), a grant ended after 30 minutes and a missing permission needed a new approval. The owner asked for the choice that agent harnesses offer: allow once, or allow all in this session.

**Decision.** The connection, import, Save As and export dialogs offer **Allow All in This Session** beside the plain choice.

- From a connection dialog it grants every live permission. From a request dialog it answers that request and leaves the permissions as they are.
- Later imports, Save As and exports of that grant skip the dialog, except the first file of a project that was never saved ([ADR-094](0094-a-folder-for-each-new-project.md)). They keep the same methods, `pending` reply, status polling and errors, so existing clients work unchanged.
- It replaces the 30-minute limit with the life of the client process, which KJ follows through a process handle opened when the client asks for access. If Windows refuses the handle, the 30 minutes remain.
- It ends when the project is replaced or closed, the client disconnects or its process exits, or the musician revokes access. It is held in memory only.
- `session.describe` and `session.permissions` report `confirmationRequired`.

**Limits that stay.** File validation, pinned handles, base revisions, size and batch limits, one pending request at a time. Without a dialog KJ still picks the folder and a free name, so a client cannot choose a path for a save or export, or replace another file.

**Consequences.** A client with this choice can read any local audio file that passes the import checks into the project, and create project and WAV files in the project's folder, unseen until the status, asset list or files show it. The dialogs state the scope, the Session menu and status mark the client, Escape denies, and the plain choices come first. A credential used from several short-lived processes loses access when the process that requested it exits.

**Alternatives.** Remembering a client by name or program was rejected: labels are unverified and any local process could reuse them. Remembering folders needs its own management and does not remove the other questions. Granting every permission from a request dialog would widen access from a question about one file.

**Evidence.** The Windows MCP import and export workflows (`tests/mcp/import_workflow.py`, `tests/mcp/files_workflow.py`) cover both entry points, the ordinary limit, process exit, revocation and a new connection that asks again.
