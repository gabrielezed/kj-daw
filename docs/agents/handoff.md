# Handoff

Work in flight and the next steps. Replace entries when they finish; Git keeps history. Keep owner projects, listening archives and identified builds. Every push uploads a `KJ-windows-x64-release` CI artifact for owner testing.

## In flight

- **PLUGIN-002** in [#110](https://github.com/gabrielezed/kj-daw/pull/110), merged. [ADR-049](../decisions/0049-vst3-process-isolation.md) proposed. [Windows tests](../verification/windows-vst3-isolation.md) exercise editor crashes, hangs, both checkpoint paths and audio continuity. The editor and monitor share a presentation host independent of the retained processor. Check commercial editors, WebView2 under the single-process job limit, physical input and mixed DPI before acceptance. First use still starts audio hosts in series. Check overlapping graphs and samplers above 768 MiB.

- **ANALYSIS-001** [ADR-040](../decisions/0040-listening-analysis.md) and the track table ([ADR-056](../decisions/0056-track-table.md)) implemented, VERIFY. API-010 to API-012 done, API-008 VERIFY.
- **ANALYSIS-002 and 003** [sample analysis](../decisions/0062-sample-analysis.md), [tempo and fit](../decisions/0063-confirmed-tempo-and-fit-advice.md) implemented. Next: owner listening, recorded voices.
- **AUTO-002 and MIDI-004** instrument automation and MIDI controls ([ADR-058](../decisions/0058-instrument-automation-and-midi-controls.md)) implemented. Next: owner listening, then MIDI files in live and MCP.
- **AGENT-002** project descriptions ([ADR-059](../decisions/0059-project-descriptions.md)) implemented. Next: use in a real agent session.
- **CHOP-001** region pitch and stretch ([ADR-057](../decisions/0057-region-pitch-and-stretch.md)) implemented. Next: owner listening, then lengths that follow the tempo.
- **MIX-002** [serial compensation](../decisions/0031-serial-compensation-proposal.md) includes timing invalidation and cascaded tails. Check isolated chains under load.

- **API-004-EXPORT and TIME-003** (#78, #82): agent save, export and sections. Next: owner check: dialogs, SECTIONS lane, [Render window](../decisions/0061-render-options.md), then EXPORT-002 FLAC/MP3 and stems.
- **UX-003** audio-only tracks ([ADR-048](../decisions/0048-audio-only-tracks.md)); next UX-004 to UX-007.

## Next candidates

- SCRIPT-001 [Lua scripting](../specifications/12-scripting-runtime.md): approved, not scheduled.
- **MCP-001** [#56](https://github.com/gabrielezed/kj-daw/issues/56), integrated in #65 (VERIFY): the Go worker `kj-mcp` replaced the Python adapter. A model-driven musical task passed ([record](../verification/windows-mcp.md)). Next: native consent and listening by the owner.
- **#131** [Windows request notifications](../decisions/0064-windows-request-notifications.md): check by hand minimised and in background.
- **MIX-004** [Compressor](../engineering/native-compressor.md) (#172): host work ([ADR-067](../decisions/0067-effects-edited-in-place.md)) and engine done. Next: dedicated panel, owner listening. Then #173, #174, #175.
- **INST-003** [Wave Synth](../engineering/native-wave-synth.md) (#112): all packages implemented; the owner accepted the 16 patches. Next: owner review of the [panel](../decisions/0068-dedicated-device-panels.md).
- Built-in effects ([issue #39](https://github.com/gabrielezed/kj-daw/issues/39)).

## Owner checks still open

Windows listening for Sampler loops, crossfades and slices; native DPI, physical keyboard and mouse checks for the workspace; owner listening for VST3 effects and compensation. Details in [pending owner acceptance](../verification/owner-acceptance.md).
