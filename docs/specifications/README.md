# Specifications and traceability

Stable IDs below link approved product requirements to contracts and evidence. Baseline contracts describe supported behavior. Proposed contracts state testable direction pending validation. [Verification results](../verification/README.md) record the actual executions.

| Requirement | Contract | Implementation and acceptance |
| --- | --- | --- |
| REQ-01 | [Product](01-product-requirements.md), [Desktop](15-user-interface.md) | Windows desktop MIDI workflow exercised synthetically, owner and physical DPI checks pending |
| REQ-02 | [System](02-system-architecture.md), [Model](03-project-object-model.md), [Time](04-musical-time-and-events.md) | `foundation`, `project`; unit, audio timing and reopen |
| REQ-03 | [API](05-universal-api.md), [Transactions](06-command-and-transaction-model.md), [coverage invariant](05-universal-api.md#full-api-coverage-invariant) | `api`, `commands`; stale writer, rollback, preview and CLI discovery; `[coverage]` contract tests |
| REQ-04 | [Persistence](07-persistence-and-assets.md) | `persistence`, `platform`; round trip, failure and malformed fixture tests |
| REQ-05 | [Musical history](08-version-control.md), [Variants](19-variants-and-history.md) (proposed) | Session undo/redo tested; persistent branching, revisions and merge NOT RUN |
| REQ-06 | [Audio engine](09-audio-engine.md), [Graph](10-processing-graph.md), [Wave Synth](18-wave-synth.md) (proposed) | `audio`; offline PCM/WAV and reference playback tests. Device callback smoke PASS on one Windows endpoint; deadlines and graph checks NOT RUN |
| REQ-07 | [Plugin hosting](11-plugin-hosting.md) | Plugin lifecycle and platform matrix NOT RUN |
| REQ-08 | [Scripting](12-scripting-runtime.md), [MCP](13-mcp-and-agent-protocol.md), [Security](16-security-model.md) | MCP worker implemented. Lua script process implemented (S1); sandbox and client workflow NOT RUN |
| REQ-09 | [Analysis](14-audio-analysis.md) | Audio export substrate tested; analyzers and observation API NOT RUN |
| REQ-10 | [Extension SDK](17-extension-sdk.md) | Version/permission compatibility checks NOT RUN |
