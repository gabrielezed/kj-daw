# Handoff

Work in flight and the next steps. Replace entries when they finish; Git keeps history. Keep owner projects, listening archives and identified builds. Every push uploads a `KJ-windows-x64-release` CI artifact for owner testing.

## In flight

- **#39, #40, #43** on `codex/chop-and-mix`, based on #60 (56e9bbf) including #58 and #59. Six mix processors, Sampler schema 3 and streamed transient summaries. Check [coverage](../engineering/api-coverage.md) and MIX-003, CHOP-001 and ANALYSIS-001 before promotion. Separate #61 concerns history.

- **DEVICE-002** integrated in #47 (VERIFY): device rules apply once to the final state of each batch ([ADR-039](../decisions/0039-device-parameter-semantics.md#device-002-amendment), accepted with DEVICE-001 in #45).
- **#38 and #41** in #48 (`fix/automation-chunks-and-headless-ids`): chunked automation operations (`automation.add-points`, `automation.replace-range`, `automation.remove-range`) and JSON created-ID receipts from `kj-headless apply` / `preview --report`.
- **ANALYSIS-001**: [ADR-040](../decisions/0040-listening-analysis.md) accepted by the owner; increment 1 analyzers (loudness, bands, stereo), bar segments and A/B comparison work in `kj-headless analyze --analyzers`, live `analysis.submit` and MCP `kj_analyze_audio`; increment 2: stems in headless, live and MCP and streamed long headless renders are done; streaming for live jobs would need a non-retained job kind. API-010, API-011 and API-012 are done (#49 to #52); API-008 is VERIFY.
- **HISTORY-002**: [ADR-041](../decisions/0041-semantic-project-diff.md) semantic diff done in headless (`diff`), live `history` and `kj_history` (`compare`); [ADR-042](../decisions/0042-three-way-combination.md) combination plan (`combine`) implemented in headless, live and `kj_history`. Next: reordering, insert chains and audio items.
- **MIX-002** compensation: phase 1 done. Next are prepared epochs, loop-start priming, cascaded tails and timing invalidation ([ADR-031](../decisions/0031-serial-compensation-proposal.md)).

## Next candidates

- SCRIPT-001 runtime evaluation, which needs an owner decision on the candidate runtimes.
- **MCP-001** [#56](https://github.com/gabrielezed/kj-daw/issues/56), `codex/native-mcp-worker` from #63. All tool shapes routed. Poll status before listing. Reconcile conformance's static list, duplicate-ID errors (desktop invalid), and unauthorized reasons (revoked/expired). Configure stdio command in `services/mcp/tests`. Replace direct LiveClient paths in pattern, render_analysis, timing and transport. Parameterize assets, channel_rack, history, live, production, provider, retained and vst3 workflows too. Adapt codex and verify Claude Code. Run both servers in Windows CI until parity, then move the harness and skill, remove `services/mcp/kj_mcp`, update [MCP setup](../engineering/mcp.md) for both clients and archive ADR-009.
- Built-in effects ([issue #39](https://github.com/gabrielezed/kj-daw/issues/39)), per-chop pitch and stretch ([issue #40](https://github.com/gabrielezed/kj-daw/issues/40)).

## Owner checks still open

Windows listening for Sampler loops, crossfades and slices; native DPI, physical keyboard and mouse checks for the workspace; owner listening for VST3 effects and compensation. Details in [pending owner acceptance](../verification/owner-acceptance.md).
