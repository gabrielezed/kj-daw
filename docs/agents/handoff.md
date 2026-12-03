# Current engineering handoff

The integrated baseline is `main` at `4d231b88f972a0fe08a18cccaa44190474481897`, the merge of [PR #2](https://github.com/gabrielezed/kj-daw/pull/2). Use `codex/live-transport` and [draft PR #3](https://github.com/gabrielezed/kj-daw/pull/3) for the [active milestone](../roadmap/active-milestone.md).

API-003 adds separately authorized transport and device observations and explicit Play, Pause, Stop and Seek over live IPC and MCP. The verified build uses clean source `3c57cc2bda61a61d4a9528c3446d15cd759840d5`. Independent runtime, state-invariant and hardware checks passed. See [ADR-010](../decisions/0010-authorized-live-transport.md), the [runtime reference](../engineering/live-transport.md) and [verification](../verification/windows-transport.md).

1. Collect native consent, interactive Codex and owner playback evidence. Preserve the outstanding MIDI, API-002, MCP-001 and RT-001 gates in the [backlog](../roadmap/backlog.md).
2. Obtain owner authorization to delete local and remote `codex/refoundation` and `codex/mcp-integration`. Both were verified as ancestors of the integrated baseline. Recheck for new unique work before deleting.
3. After API-003 review, start API-004 with immutable bounded rendering and separately scoped signal analysis. Durable export remains a distinct publication and authorization problem.
