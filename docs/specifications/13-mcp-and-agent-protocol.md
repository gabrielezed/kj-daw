# MCP and agent protocol

Authorized Windows [runtime tools](../engineering/live-transport.md) expose transport and device observation plus explicit Play, Pause, Stop and Seek. An admitted operation can finish after cancellation. Uncertain delivery requires fresh observation before deciding on another action.

**Implemented Windows slice.** The [MCP stdio adapter](../engineering/mcp.md) uses the official Python SDK with independent negotiation and the authorized desktop live protocol. It exposes session discovery, musician-controlled grants, revisioned musical queries, registry-derived typed edits and shared history. Preview and commit are distinct, and the adapter retains uncertain writes only for explicit recovery within its process. Revision-pinned render and time-domain measurements are available in the [audio extension](../engineering/render-analysis.md). Scripts, event subscription and durable variants remain proposed.

**Follow-on contract for REQ-08.** Continue independent MCP and Universal API negotiation as new capabilities are added. Evaluate SDK upgrades against installation footprint, cancellation, transport and schema fidelity.

Pair explicitly with a known local session and project. A session descriptor exposes granted capabilities, selected context and API version. Discovery uses a compact tool surface and paginated schemas. Typed project queries, script validation, previewed batch execution, semantic changes, render and analysis and revision controls route through the same command/query layer. Gate file exports and external data access separately. Track job deadline and request ID; cancelling discards an unpublished result. Use structured errors with stable codes, retry hints where safe and no sensitive path/token exposure.

Acceptance starts with only an authorized connection and a musical request. A fresh client identifies context, discovers operations, builds an original algorithm, applies it to a preview or variant, renders and interprets results, corrects a mistake and returns editable data. Run deterministic conformance and real-client (initially Codex) workflows separately. Multi-project routing, transport and permission UX are open.
