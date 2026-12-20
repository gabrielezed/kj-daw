# Handoff

Work in flight and the next steps. Replace entries when they finish; Git keeps history. Keep owner projects, listening archives and identified builds. Every push uploads a `KJ-windows-x64-release` CI artifact for owner testing.

## In flight

- **DEVICE-002** is VERIFY: device rules apply once to the final state of each batch ([ADR-039](../decisions/0039-device-parameter-semantics.md#device-002-amendment), accepted with DEVICE-001 in #45). Next is API-010 once ADR-036 is approved, otherwise API-012, in the [remediation sequence](../roadmap/README.md#coverage-remediation-sequence).
- **API-008** is VERIFY; API-009 is DONE. [ADR-036](../decisions/0036-provider-semantic-operations.md) needs owner approval before API-010 starts.
- **MIX-002** compensation: phase 1 done. Next are prepared epochs, loop-start priming, cascaded tails and timing invalidation ([ADR-031](../decisions/0031-serial-compensation-proposal.md)).

## Next candidates

- ANALYSIS-001 listening data for agents, structured JSON only ([issue #43](https://github.com/gabrielezed/kj-daw/issues/43)).
- Built-in effects ([issue #39](https://github.com/gabrielezed/kj-daw/issues/39)), per-chop pitch and stretch ([issue #40](https://github.com/gabrielezed/kj-daw/issues/40)), automation record limit ([issue #38](https://github.com/gabrielezed/kj-daw/issues/38)), created IDs from `kj-headless apply` ([issue #41](https://github.com/gabrielezed/kj-daw/issues/41)).

## Owner checks still open

Windows listening for Sampler loops, crossfades and slices; native DPI, physical keyboard and mouse checks for the workspace; owner listening for VST3 effects and compensation. Details in [pending owner acceptance](../verification/owner-acceptance.md).
