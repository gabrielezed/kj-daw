# Security and privacy

Exact runtime pairing requests use separate `transport.read`, `transport.control` and `device.read` scopes approved by the musician. Legacy project grants carry no runtime permissions. See the [runtime reference](../engineering/live-transport.md).

The Windows desktop implements explicit local, per-session read and edit grants. See the [protocol threat model and lifecycle](../engineering/live-protocol.md) for admission, expiry, revocation and resource bounds.

The [MCP adapter](../engineering/mcp.md) keeps the desktop-issued ticket in its process memory and maps allowed tools to the chosen session. The model receives only the granted scope and public session identity. The process opens the local pipe with security identification and checks its PID. MCP adds no network listener, script execution or file grant.

**Proposed contract for REQ-08.** Human control grants read, edit, render, export, extension load and external disclosure separately per project and session. Default local access applies least privilege, short expiry and explicit revocation. Requests validate version, principal, project binding, operation schema, revision and resource budgets before creating a job. Record safe metadata and outcomes without recording tokens, confidential media or full script contents by default.

Treat file contents, plugins, scripts and protocol inputs as untrusted. Keep work outside the audio process where isolation is needed; constrain IPC message size and file access, cancel outstanding work on revocation, and ensure isolated workers have no inherited credentials or ambient network. Staged exports validate allowed directories and publish only after permission and collision checks. Review path traversal, reparse points, symlink races, zip expansion and plugin scanning before adding remote file operations.

Accept denial without project state change for wrong project, expired token, unsupported operation, malformed payload and permission revocation in flight. Baseline local CLI trusts user-selected paths and offers no sandbox or remote trust boundary.

API-004 grants `audio.render` and `audio.analyze` independently through exact scoped consent. `project.read` accompanies rendering, and candidate validation additionally requires `project.write`. Job handles are session- and grant-bound. See the [audio ownership and lifecycle contract](../engineering/render-analysis.md).

Desktop and CLI authorize their own exact local WAV destinations. Managed storage and project documents are protected at that boundary. A remote client can only propose a file name under the `project.save` or `audio.export` scope. KJ chooses the folder and the musician confirms each new file ([ADR-051](../decisions/0051-agent-save-and-export.md)). [Local publication contract](../engineering/production-export.md#destination-and-cancellation)

Plug-in discovery runs only in the constrained scanner process. Since [ADR-030](../decisions/0030-automatic-plugin-discovery.md) a discovered VST3 plug-in loads into the desktop without a confirmation when the musician chooses it or opens a project that uses it. Its binary digest is still checked and pinned. Opening a project never starts a scan.

[API-008](08-version-control.md#live-musical-history-v1) requires explicit `history.read` with `project.read`. Request `history.checkpoint` for persistent snapshots, `history.manage` for reference changes and `history.restore` with `project.write` for working replacement. Legacy pairing grants none of these. Save As changes the writer and history token. Replacement invalidates the session. Paths, credential disclosure and automatic historical plug-in admission are excluded.

Authorized audio asset import ([ADR-046](../decisions/0046-authorized-audio-asset-import.md)) requires an explicit `assets.import` grant together with `project.write` and `project.read`; legacy pairing and other scopes never imply it. Each request requires separate musician confirmation in KJ showing the absolute path, exact byte size and detected audio format before decoding. The desktop alone opens and validates the local regular file through a symlink-free pinned handle (rejecting traversal, redirects, directories, devices, URLs, globs, non-audio files and oversized inputs) and decodes from that same handle on approval. `kj-mcp` passes only the path string and name and gains no filesystem, directory-listing or network authority. Denial (`import_denied`) or timeout (`timeout`) releases the handle and leaves the project unchanged.
