# Next increment: authorized control of the open session

The desktop owns its `Session` through `WorkspaceState`. The CLI constructs an independent session from a file. Using a file copy does not provide synchronization with an open session. Shared command semantics already allow parity tests without creating a second project model.

API-002 should first extract or wrap the desktop session boundary as an in-process control host. Give each open session an opaque identity and a versioned discovery descriptor. Resolve queries on immutable snapshots. Run writes through the same revision-checked command service on the control thread. Return structured result/error payloads, created IDs and the committed revision. Separate workspace selection/viewport query, transport and file effects from persistent transactions.

Proposed Windows-first transport is a current-user local named pipe with explicit app authorization and a per-session capability. Before implementation, agree on endpoint lifetime, discovery, authority, input limits, cancellation, lifecycle on project switch and testing. Published document state and notifications must come from the elected session, with bounded subscriber queues. Avoid accepting paths or arbitrary commands from the initial transport.

Acceptance: with one edited project open and a second process, discover the revision and active document; query its note IDs; perform an authorized atomic group move; observe the GUI and undo from it; reject stale revision, closed session and unauthorized requests. Add version negotiation and bounded response checks before scripting or MCP.
