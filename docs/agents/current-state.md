# Current state

What works today, at area level. Counts and inventories are in [generated state](generated-state.md). Ticket status is in the [backlog](../roadmap/backlog.md). Most user-facing features are VERIFY: implemented and tested, with owner listening or interaction acceptance still open ([pending checks](../verification/owner-acceptance.md)). Replace rows when they change; do not append history.

| Area | Status | Boundary |
| --- | --- | --- |
| Platforms | Core and CLI on Linux and Windows; desktop, live session, MCP and VST3 on Windows x64 only | No macOS build in CI. The desktop depends on Windows named pipes and VST3 scanning. |
| Project model and storage | Implemented | Tracks with nesting, MIDI clips, reusable sources, multi-instrument patterns, audio regions with takes, tempo and meter maps. Recoverable single-writer saves, SHA-256 audio store, migration from every earlier format. [Formats](../engineering/project-formats.md) |
| API and transactions | Implemented | One operation registry for GUI, CLI, live session and MCP. Preview, stale-base rejection, atomic commit, shared undo and redo. Full API coverage is mandatory; remaining gaps follow the [remediation sequence](../roadmap/README.md#coverage-remediation-sequence). [Coverage](../engineering/api-coverage.md) |
| History | Checkpoints and named variants, also from MCP | Stored beside the project ([ADR-032](../decisions/0032-checkpoints-and-variants.md), [ADR-037](../decisions/0037-live-musical-history.md)). Semantic diff, comparison and merge are planned (HISTORY-002). |
| Audio engine | Serial stereo routing, groups, sends, inserts, automation, streamed WAV export | Plug-in delay compensation phase 1 of [ADR-031](../decisions/0031-serial-compensation-proposal.md). RT-001 is PARTIAL: no automated real-time safety or endurance checks. Multicore is planned. |
| Devices | Reference Sine, Poly Synth, Sampler (schema 2), Drive | Registered providers with descriptor-backed parameters. Parameter semantics and provider operations are open (DEVICE-001, [ADR-036](../decisions/0036-provider-semantic-operations.md) proposed). No built-in EQ, compressor, filter, delay or reverb yet. |
| Plug-ins | VST3 instruments and effects on Windows x64 | Automatic discovery, load on first use, original editors ([ADR-030](../decisions/0030-automatic-plugin-discovery.md)). No AU or CLAP. |
| Desktop | Production and Mixing workspaces | Arrangement, Channel Rack, Piano Roll with typing keyboard, floating mixer and FX chains, Sampler editor, audio import, dark theme by default. [Desktop contract](../specifications/15-user-interface.md) |
| Agent integration | Authorized live session and MCP adapter | The musician approves each connection and scope. Agents read and edit through discovery and transactions, control transport, render revisions or candidates and analyze peak, RMS and saturation. Richer listening analysis is [issue #43](https://github.com/gabrielezed/kj-daw/issues/43). [MCP](../engineering/mcp.md) |
| Not started | Scripting runtime, SDK, recording, macOS | SCRIPT-001, SDK-001, AUDIO-001 recording. |
