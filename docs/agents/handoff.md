# Current engineering handoff

The integrated baseline is `main` at `1c0cff46c8e1ef35fc1fb7fb8ac74ce5da70be4f`, the merge of [PR #1](https://github.com/gabrielezed/kj-daw/pull/1). Use `codex/mcp-integration` for MCP-001 and check its current PR before making changes. Follow the [Git workflow](git-workflow.md) and [active milestone](../roadmap/active-milestone.md).

MCP-001 adds an independent Python stdio adapter on the authorized Windows session. Read the [MCP guide](../engineering/mcp.md), [ADR-009](../decisions/0009-mcp-same-session-adapter.md) and [verification record](../verification/windows-mcp.md). The [live-session evidence](../verification/windows-live-session.md) identifies source `08850b1`. The [MIDI evidence](../verification/windows-midi.md) identifies source `48d1e32`.

1. Collect owner acceptance for MCP and the earlier MIDI/live gates. MIDI-001, API-001, API-002 and QA-001 remain VERIFY. MIDI-002 and RT-001 remain PARTIAL.
2. Verify branch ancestry and authorization before retiring `codex/refoundation`.
3. After MCP review, take API-003 for explicitly authorized transport and device status. Keep rendering, analysis and subscriptions in their own backlog entries.
