# Handoff

Work in flight and the next steps. Replace entries when they finish; Git keeps history. Keep owner projects, listening archives and identified builds. Every push uploads a `KJ-windows-x64-release` CI artifact for owner testing.

## In flight

- **DEVICE-002** integrated in #47 (VERIFY): device rules apply once to the final state of each batch ([ADR-039](../decisions/0039-device-parameter-semantics.md#device-002-amendment), accepted with DEVICE-001 in #45).
- **#38 and #41** in #48 (`fix/automation-chunks-and-headless-ids`): chunked automation operations (`automation.add-points`, `automation.replace-range`, `automation.remove-range`) and JSON created-ID receipts from `kj-headless apply` / `preview --report`.
- **API-010** on `claude/project-thread-j5g56j` (VERIFY): provider-declared operations ([ADR-036](../decisions/0036-provider-semantic-operations.md)), `devices.invoke`, `inserts.invoke`, headless queries, Sampler `detect-root` and `match-root`. API-008 is VERIFY.
- **MIX-002** compensation: phase 1 done. Next are prepared epochs, loop-start priming, cascaded tails and timing invalidation ([ADR-031](../decisions/0031-serial-compensation-proposal.md)).

## Next candidates

- API-011 live and MCP device queries, then API-012 automated parity checks.
- ANALYSIS-001 listening data for agents, structured JSON only ([issue #43](https://github.com/gabrielezed/kj-daw/issues/43)).
- Built-in effects ([issue #39](https://github.com/gabrielezed/kj-daw/issues/39)), per-chop pitch and stretch ([issue #40](https://github.com/gabrielezed/kj-daw/issues/40)).

## Owner checks still open

Windows listening for Sampler loops, crossfades and slices; native DPI, physical keyboard and mouse checks for the workspace; owner listening for VST3 effects and compensation. Details in [pending owner acceptance](../verification/owner-acceptance.md).
