# ADR-045 Native MCP worker

Status: accepted by the owner on 21 December 2026, implemented. Supersedes [ADR-009](../archive/0009-mcp-same-session-adapter.md). [Issue #56](https://github.com/gabrielezed/kj-daw/issues/56) defines the acceptance gates.

## Decision

Ship `kj-mcp` as a separately versioned Go executable launched by the MCP host over stdio. The [official Go SDK](https://github.com/modelcontextprotocol/go-sdk) owns MCP framing, negotiation, cancellation and tool publication. Pin the v1 SDK and Windows bindings in the worker module. A musician needs no interpreter, environment manager or SDK. The installer and future updater can replace this binary alone when MCP changes. Protocol parsing stays outside the desktop and audio process. Stdout carries only MCP. Closing stdin ends the worker with a bounded attempt to release the grant.

The SDK's v1 compatibility guarantee reduces upgrade work. Go contexts express cancellation and uncertain delivery directly. A sequential translator gains little from Rust's extra guarantees and drop-based asynchronous cancellation. Cross-compilation simplifies CI, packaging and signing. Loopback HTTP would lose pipe peer identity, require port discovery, Origin and DNS rebinding defenses, tokens and expiry management, and couple protocol updates to desktop releases. No listener is allowed.

## Authority and compatibility

Preserve [ADR-008](0008-authorized-local-session-access.md). Select a local endpoint explicitly, request security identification, and check its kernel server PID before sending bytes. Keep credentials in memory and out of tool results and diagnostics. The musician approves each grant. Scopes, expiry, revocation and document replacement remain desktop decisions. No filesystem, network or device configuration authority is added.

The worker supports live protocol 1, operation API 1 and method schema 1. Hello checks identity and versions before requesting consent. Poll status to complete pairing. Check the authorized discovery profiles and their version flags before publishing any bound tools. The supported version for each advertised extension is 1. Reject incompatible versions with a version error and release the binding. MCP, IPC, operation API and project format evolve independently.

Generate tools at runtime from typed live methods, command profiles and history discovery. [ADR-071](0071-tools-listed-before-approval.md) lists the same tools before approval from a shipped description. Only session bootstrap and recovery are intrinsic. Keep compatibility aliases and record encoding in the translator. Domain validation, error details, revision checks, preview, atomic commit and shared undo/redo stay in KJ. Bound input, frames and records. Allow one outstanding call; others wait their turn ([ADR-095](0095-calls-take-turns.md)). Cancellation closes the connection. An admitted write may complete. Retain the exact bytes and ID of an uncertain write, block further writes and require a status inspection before explicit retry or discard. Retry can admit a previously unexecuted write. Observe transport or list audio jobs after uncertain delivery. Never replay automatically.

## Migration

Done. The Python adapter stayed until both servers passed the same Windows stdio workflows in CI, including authorization, recovery and audio. It is now removed. The workflows remain in `tests/mcp` as an independent Python SDK client, test-only, and CI runs them against the worker alone. The agent skill lives beside the worker. Revisit the live schema when a new record grammar cannot be expressed additively.
