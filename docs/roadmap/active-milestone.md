# MCP-SESSION-01 Authorized Windows MCP access

**Status: VERIFY.** MCP-001 makes the existing Windows live MIDI surface accessible to an independent standard MCP client. The [backlog](backlog.md) owns task status.

The [verification record](../verification/windows-mcp.md) separates adapter contracts, independent stdio negotiation, live desktop and callback tests, a Codex run, and the musician's acceptance. The [engineering reference](../engineering/mcp.md) documents the available tools and owner walkthrough.

PR #1 integrated LIVE-SESSION-01 into `main`. Its unresolved API-002 manual consent, MIDI-001 and API-001 owner acceptance, MIDI-002 overlap and focus, QA-001 native verification and RT-001 callback work remain open.

Recommended after this review: API-003. Establish distinct permissions and time/transport queries before adding bounded runtime operations.
