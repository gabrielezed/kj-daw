# Does an MCP edit undo in the open desktop?

- ID: clients
- Category: system
- Scope: Access, scopes and shared transactions
- Reviewed: b1fec5aa0fd391a1db218a954412c4197c60a605
- Implementation: implemented
- Evidence: [IPC](../verification/windows-live-session.md), [transport](../verification/windows-transport.md) and [adapter](../verification/windows-mcp.md) cover distinct clients. [Routing checks](../verification/windows-routing.md) cover the serial subset. [Windows history and sampler checks](../verification/windows-musical-history.md) cover the independent client.
- Sources: [Gateway](../../modules/ui/core/LiveSession.cpp), [API](../../modules/api/api.cpp), [worker](../../services/mcp-worker/internal/tools/routes.go), [ADR-008](../decisions/0008-authorized-local-session-access.md)
- Related: [Model](model.md) · [Rendering](render.md) · [Coverage](coverage.md)
- Limits: Windows live slice. Host approval and script coverage are independent.
- Open: Which host prompts and revocation paths still need a musician-observed trial?
- Currency: current

## Explanation

Yes for an authorized committed edit to the current session. The MCP worker discovers supported operations and forwards to local IPC. Desktop dispatch reconciles the same snapshot, selection and playback as a GUI edit. A CLI working on a file uses its own Session. Equal revision numbers across those sessions establish no common history.

Enable local access explicitly. The local user pipe limits connections. Review the PID and requested authority, treat the client label as a hint and keep scoped tickets private. Check session identity and workspace generation before dispatch, then the write base. Replacement invalidates old authority. Save As preserves the session. A same-account malicious process remains a risk.

A transport request changes runtime intent without committing music. A candidate render needs its own authority and immutable inputs. Neither grants arbitrary file access or executable admission. Consult [protocol](../engineering/live-protocol.md) and [coverage levels](../engineering/api-coverage.md) before assuming an operation exists. L5 does not imply L4.

Request [routing discovery](../engineering/api-coverage.md#routing-profile) for 93 commands and effect descriptors. Query routing at a checked revision via [desktop dispatch](../../modules/ui/core/LiveSession.cpp). The pattern profile still returns 63 commands.

Each audio item in the routing page carries its fades, properties, group and takes, so a client can read before it writes. Discover `kj_history` for separately authorized durable operations. Checkpoint before switching. Select and open reset undo and transport and end every grant. Reconnect for the new session. [Authority](../decisions/0037-live-musical-history.md).

Routing clients can create a child or place an existing manifest asset at a tick. Local import stays with the desktop. See [track lanes](../decisions/0025-track-lanes.md) and [Windows checks](../verification/windows-workspace.md).
