# Does an MCP edit undo in the open desktop?

- ID: clients
- Category: system
- Scope: Access, scopes and shared transactions
- Reviewed: 66e72f275ca6f628cd2716549a686a475f75fb3f
- Implementation: implemented
- Evidence: [IPC](../verification/windows-live-session.md), [transport](../verification/windows-transport.md) and [adapter](../verification/windows-mcp.md) cover distinct clients.
- Sources: [Gateway](../../modules/ui/core/LiveSession.cpp), [API](../../modules/api/api.cpp), [adapter](../../services/mcp/kj_mcp/registry.py), [ADR-008](../decisions/0008-authorized-local-session-access.md)
- Related: [Model](model.md) · [Rendering](render.md)
- Limits: Windows live slice. Host approval and script coverage are independent.
- Open: Which host prompts and revocation paths still need a musician-observed trial?
- Currency: current

## Explanation

Yes for an authorized committed edit to the current session. The adapter discovers supported operations and forwards to local IPC. Desktop dispatch reconciles the same snapshot, selection and playback as a GUI edit. A CLI working on a file uses its own Session. Equal revision numbers across those sessions establish no common history.

Enable local access explicitly. The local user pipe limits connections. Review the PID and requested authority, treat the client label as a hint and keep scoped tickets private. Check session identity and workspace generation before dispatch, then the write base. Replacement invalidates old authority. Save As preserves the session. A same-account malicious process remains a risk.

A transport request changes runtime intent without committing music. A candidate render needs its own authority and immutable inputs. Neither grants arbitrary file access or executable admission. Consult [protocol](../engineering/live-protocol.md) and [coverage levels](../engineering/api-coverage.md) before assuming an operation exists. L5 does not imply L4.
