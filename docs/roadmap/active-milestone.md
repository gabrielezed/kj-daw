# LIVE-TRANSPORT-01 Authorized Windows transport

**Status: VERIFY.** API-003 exposes the shared desktop transport and device observations through scoped Windows IPC and MCP. The [runtime contract](../engineering/live-transport.md) and [verification record](../verification/windows-transport.md) separate runtime acceptance, callback observations and unchanged persistent state.

[PR #2](https://github.com/gabrielezed/kj-daw/pull/2) integrated MCP-SESSION-01. MCP-001 interactive Codex and owner acceptance, API-002 native consent, MIDI-001, MIDI-002, API-001, QA-001 and RT-001 keep their separate [backlog gates](backlog.md).

Next, target API-004 for bounded in-memory rendering of an immutable revision and separately authorized signal analysis. Keep durable export behind explicit destination authority and the relevant persistence prerequisite.
