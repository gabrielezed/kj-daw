# Handoff

Work in flight and the next steps. Replace entries when they finish; Git keeps history. Keep owner projects, listening archives and identified builds. Every push uploads a `KJ-windows-x64-release` CI artifact for owner testing.

## In flight

- **PLUGIN-002** in [#110](https://github.com/gabrielezed/kj-daw/pull/110) on `astra/editor-isolation` after #109 (`bff89f5`), separate worktree for concurrent MCP edits until integration. [ADR-049](../decisions/0049-vst3-process-isolation.md) proposed. [Windows tests](../verification/windows-vst3-isolation.md) exercise editor crashes, hangs, both checkpoint paths and audio continuity. The editor and monitor share a presentation host independent of the retained processor. Check commercial editors, WebView2 under the single-process job limit, physical input and mixed DPI before acceptance. First use still starts audio hosts in series. Check overlapping graphs and samplers above 768 MiB.

- **DEVICE-002** integrated in #47 (VERIFY): device rules apply once to the final state of each batch ([ADR-039](../decisions/0039-device-parameter-semantics.md#device-002-amendment), accepted with DEVICE-001 in #45).
- **#38 and #41** in #48 (`fix/automation-chunks-and-headless-ids`): chunked automation operations (`automation.add-points`, `automation.replace-range`, `automation.remove-range`) and JSON created-ID receipts from `kj-headless apply` / `preview --report`.
- **ANALYSIS-001** [ADR-040](../decisions/0040-listening-analysis.md) implemented through stems and streamed headless renders. Live streaming needs a non-retained job kind. API-010 to API-012 done, API-008 VERIFY.
- **#103, #105, #106, #107** integrated together. Open: MIDI-004 live/MCP, sidechain (#81), tracks by sections table (#79).
- **MIX-002** [serial compensation](../decisions/0031-serial-compensation-proposal.md) includes timing invalidation and cascaded tails. Check isolated chains under load.

- **UX-003** audio-only tracks ([ADR-048](../decisions/0048-audio-only-tracks.md)); next UX-004 to UX-006.

## Next candidates

- SCRIPT-001 runtime evaluation, which needs an owner decision on the candidate runtimes.
- **#131** `codex/system-notifications` isolates MCP edits until integration. Check [Windows alerts](../decisions/0056-windows-request-notifications.md) minimised and in background.
- **MCP-001** [#56](https://github.com/gabrielezed/kj-daw/issues/56), integrated in #65 (VERIFY): the Go worker `kj-mcp` replaced the Python adapter. ADR-045 is accepted. The CI Windows package ships it with its skill. A model-driven musical task passed ([record](../verification/windows-mcp.md)). Next: native consent and listening by the owner.
- Built-in effects ([issue #39](https://github.com/gabrielezed/kj-daw/issues/39)), per-chop pitch and stretch ([issue #40](https://github.com/gabrielezed/kj-daw/issues/40)).

## Owner checks still open

Windows listening for Sampler loops, crossfades and slices; native DPI, physical keyboard and mouse checks for the workspace; owner listening for VST3 effects and compensation. Details in [pending owner acceptance](../verification/owner-acceptance.md).
