# Handoff

Work in flight and the next steps. Replace entries when they finish; Git keeps history. Keep owner projects, listening archives and identified builds. Every push uploads a `KJ-windows-x64-release` CI artifact for owner testing.

## In flight

- **PLUGIN-002** draft [#92](https://github.com/gabrielezed/kj-daw/pull/92), `astra/plugin-isolation` includes main 868b440. Separate worktree protects local edits until integration. [ADR-049](../decisions/0049-vst3-process-isolation.md) proposed. [CI](../verification/windows-vst3-isolation.md) v2 sync p99 at 64/128/256 frames was 293.5/187.2/245.7 µs for FX and 291.5/408.7/316.2 for instruments. Only pipelined instruments missed twice. Windows effects isolate admission, DSP and renders with eight reservations and one callback deadline. First use waits. CI FX startup reached 3.42 s. Step 5 must retain fault latches across graph swaps, publish versioned health and authorize generation-checked runtime restart. Then FX LED, safe reopen and MCP crash/hang workflow. Verify transport and undo. Instruments and editors still run in KJ.

- **DEVICE-002** integrated in #47 (VERIFY): device rules apply once to the final state of each batch ([ADR-039](../decisions/0039-device-parameter-semantics.md#device-002-amendment), accepted with DEVICE-001 in #45).
- **#38 and #41** in #48 (`fix/automation-chunks-and-headless-ids`): chunked automation operations (`automation.add-points`, `automation.replace-range`, `automation.remove-range`) and JSON created-ID receipts from `kj-headless apply` / `preview --report`.
- **ANALYSIS-001** [ADR-040](../decisions/0040-listening-analysis.md) implemented through stems and streamed headless renders. Live streaming needs a non-retained job kind. API-010 to API-012 done, API-008 VERIFY.
- **HISTORY-002** semantic diff and combination available in headless, live and MCP ([ADR-042](../decisions/0042-three-way-combination.md)).
- **MIX-002** [serial compensation](../decisions/0031-serial-compensation-proposal.md) includes timing invalidation and cascaded tails. Check isolated chains under load.

- **UX-003** audio-only tracks ([ADR-048](../decisions/0048-audio-only-tracks.md)); next UX-004 to UX-006.

## Next candidates

- SCRIPT-001 runtime evaluation, which needs an owner decision on the candidate runtimes.
- **MCP-001** [#56](https://github.com/gabrielezed/kj-daw/issues/56), integrated in #65 (VERIFY): the Go worker `kj-mcp` replaced the Python adapter. ADR-045 is accepted. The CI Windows package ships it with its skill. A model-driven musical task passed ([record](../verification/windows-mcp.md)). Next: native consent and listening by the owner.
- Built-in effects ([issue #39](https://github.com/gabrielezed/kj-daw/issues/39)), per-chop pitch and stretch ([issue #40](https://github.com/gabrielezed/kj-daw/issues/40)).

## Owner checks still open

Windows listening for Sampler loops, crossfades and slices; native DPI, physical keyboard and mouse checks for the workspace; owner listening for VST3 effects and compensation. Details in [pending owner acceptance](../verification/owner-acceptance.md).
