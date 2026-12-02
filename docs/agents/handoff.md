# Current engineering handoff

The integrated baseline is `main` at `1c0cff46c8e1ef35fc1fb7fb8ac74ce5da70be4f`, the merge of [PR #1](https://github.com/gabrielezed/kj-daw/pull/1). Use `codex/mcp-integration` and [draft PR #2](https://github.com/gabrielezed/kj-daw/pull/2) for MCP-001. Follow the [Git workflow](git-workflow.md) and [active milestone](../roadmap/active-milestone.md).

MCP-001 adds an independent Python stdio adapter on the authorized Windows session. The verified build uses clean source `ea1659f8ad84ffd898bc2c0662e0e34756d42670`. The deterministic MCP/desktop workflow passed. Codex loaded the tools, but its noninteractive approval policy blocked `kj_connect`. Read the [MCP guide](../engineering/mcp.md), [ADR-009](../decisions/0009-mcp-same-session-adapter.md) and [verification record](../verification/windows-mcp.md). Prior builds remain identified at `08850b1` for IPC and `48d1e32` for MIDI.

1. Run the Codex musical walkthrough interactively with tool approval and collect owner acceptance for MCP and the earlier MIDI/live gates. MIDI-001, API-001, API-002 and QA-001 remain VERIFY. MIDI-002 and RT-001 remain PARTIAL.
2. Verify branch ancestry and authorization before retiring `codex/refoundation`.
3. After MCP review, take API-003 for explicitly authorized transport and device status. Keep rendering, analysis and subscriptions in their own backlog entries.
