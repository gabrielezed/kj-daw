# AUDIO-FEEDBACK-01 Revision-pinned rendering and analysis

**Status: VERIFY.** API-004 adds bounded immutable reference rendering from an active revision or a candidate and separately scoped time-domain analysis over Windows IPC and MCP. See the [audio contract](../engineering/render-analysis.md) and [verification record](../verification/windows-render-analysis.md). The desktop and headless WAV paths retain PCM semantics. Headless file analysis uses the same DSP.

The integrated baseline includes [PR #3](https://github.com/gabrielezed/kj-daw/pull/3). MIDI-001, MIDI-002, QA-001, API-001, API-002, MCP-001, API-003 and RT-001 keep their separate [acceptance gates](backlog.md). Owner authorization is required for integration. Owner-mediated native consent and live candidate comparison passed. The Codex host tool approvals, owner publication and undo, and multi-DPI dialog verification are separate gates.

Next, prioritize PERSIST-001 crash recovery for project saves. Define recoverable publication state and failure handling, verify crash points with synthetic versioned fixtures, and preserve the original project until recovery succeeds. This unlocks ARR-001 linked source and placement evolution and future durable export. Keep the system's in-memory signal feedback independent of these file guarantees.
