# Instructions for KJ coding agents

KJ is a native C++20 DAW for musicians, built so that AI agents can work on a session through the same operations as the GUI: discovery, preview, revisioned commits, shared undo and audio feedback. Agents write the code. Their decisions must rest on the build, the tests and these files, in that order.

## Read first

1. [Generated state](docs/agents/generated-state.md): versions, operations, queries, providers, CLI and MCP tools, produced from the build. It beats any prose.
2. [Current state](docs/agents/current-state.md): what works, what is partial and what is unverified.
3. [Handoff](docs/agents/handoff.md): work in flight and the next steps.
4. The backlog rows you were assigned in [backlog](docs/roadmap/backlog.md), and [Project Vision](PROJECT_VISION.md) before designing a feature.

Then read only the contracts your task needs, from the table at the end. Owner direction and approved specifications outrank ADRs and milestones. Material in `docs/archive/` is history: do not use it to decide anything.

## Repository map

| Path | Contents |
| --- | --- |
| `modules/` | Core libraries: `foundation`, `signal` (sample analysis), `scripting` (Lua runs), `device_contracts`, `project` (model), `commands` (edits, history), `api` (discovery, batches), `persistence`, `media`, `audio`, `platform` (OS adapters), `ui` (JUCE desktop) |
| `providers/` | Instruments and effects (`native/`), Windows VST3 hosting (`vst3/`) |
| `apps/` | `headless` CLI, `script-host` (Lua process), `desktop` JUCE app, `composition` roots that register providers |
| `services/mcp-worker/` | Go MCP worker `kj-mcp`, its tests and the `kj-daw` agent skill |
| `tests/` | Catch2 unit and contract tests, integration probes, desktop verification, fixtures; `tests/mcp/` runs the worker against real desktops |
| `tools/` | CI, documentation and live-session scripts (PowerShell 7) |

## Build and test

Linux, core and headless CLI (no desktop; macOS is not yet built in CI):

```sh
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
pwsh -File tools/check-docs.ps1
```

Use the `asan-ubsan` preset for memory and undefined-behavior checks. Windows x64 with MSVC builds the desktop: `cmake --preset desktop-release`, then build and `ctest` with the same preset. CI runs Linux release, Linux ASan/UBSan and Windows MSVC debug with desktop, MCP and live-session tests. When you change an operation, provider, CLI command or MCP tool, regenerate the state file:

```sh
pwsh -File tools/generate-agent-state.ps1 -Headless .local/build/debug/bin/kj-headless
```

Test labels and evidence levels are in [testing](docs/agents/testing.md). Report each check as PASS, FAIL, NOT RUN or BLOCKED. A passing build, a screenshot and a listening test answer different questions: an export with the right length and no clipping can still sound bad, as the [Black Voltage failure](docs/verification/black-voltage-listening-failure.md) showed.

## Invariants

**Full API coverage.** Never add GUI-only musical functionality. Every project operation the desktop offers needs a public operation, and every state it can change needs a complete public read, with preview, atomic transactions, shared undo and redo, persistence and observable results. A desktop gesture may only compose public operations. Exceptions are limited to the [justified categories](docs/specifications/05-universal-api.md#full-api-coverage-invariant). A significant feature needs a [coverage assessment](docs/agents/coverage-assessment.md); missing coverage becomes a backlog row.

**Extension boundaries.** Generic code (model, commands, storage, audio host, mixer, generic editors, MCP adapter) depends only on extension contracts, descriptors and discovery. It never names a concrete instrument, effect, parameter or algorithm. Providers own their DSP, defaults and dedicated editors and are registered explicitly at a composition root. Adding a provider must need only provider, test and registration changes. See [ownership and dependencies](docs/agents/architecture.md).

**Model and commands.** The model lives in `project`. Change invariants, validation and format compatibility together, never derive identity from array positions, and add a migration plus an old-file fixture when the format changes. Musical operations live in `commands` and are registered in `api`. Persistent mutations need a base revision and a failure-atomic transition.

**Real-time thread.** The audio callback never allocates, locks, logs, loads plugins or destroys graph resources. Prepare on a worker and publish at block boundaries.

**UI.** Follow the [desktop contract](docs/specifications/15-user-interface.md) and the knob, fader and LED panel style of the Sampler editor. Every active control maps to a real operation.

## Keeping the documentation useful

Documentation is context for the next agent. Stale text is worse than none.

- Update [current state](docs/agents/current-state.md) and [handoff](docs/agents/handoff.md) by replacing rows, not by appending paragraphs. Git and the CHANGELOG keep history. `tools/check-docs.ps1` enforces word budgets on the reading path.
- Never hand-write counts or inventories that the build can report. Extend the generator instead.
- Record changes to module boundaries and public or persistent contracts in an [ADR](docs/decisions/README.md). When a decision is fully replaced, move it to `docs/archive/` and update the index.
- Name only paths and ADRs that exist. The documentation check fails on missing ones.
- Follow the [Git workflow](docs/agents/git-workflow.md) and [workspace hygiene](docs/agents/workspace-hygiene.md). Preserve owner projects and artifacts.
- Ask the owner before changing product direction, license or fundamental workflows. Write repository content, commits and PRs in English. Talk to the owner in Italian. Quote primary sources in their original language.

## Where to look

| Task | Read |
| --- | --- |
| Project model, MIDI, musical time | [Object model](docs/specifications/03-project-object-model.md), [time](docs/specifications/04-musical-time-and-events.md), [transactions](docs/specifications/06-command-and-transaction-model.md) |
| File format or migration | [Persistence](docs/specifications/07-persistence-and-assets.md), [formats](docs/engineering/project-formats.md), [compatibility](docs/agents/compatibility-acceptance.md) |
| Undo, checkpoints, variants, merge | [History](docs/specifications/08-version-control.md), [ADR-032](docs/decisions/0032-checkpoints-and-variants.md), [ADR-037](docs/decisions/0037-live-musical-history.md) |
| Audio engine, routing, analysis | [Engine](docs/specifications/09-audio-engine.md), [graph](docs/specifications/10-processing-graph.md), [analysis](docs/specifications/14-audio-analysis.md), [render and analysis](docs/engineering/render-analysis.md), [samples](docs/engineering/sample-analysis.md) |
| Instruments and effects | [Provider contract](docs/engineering/device-providers.md), [Sampler](docs/engineering/native-sampler.md), [Wave Synth](docs/engineering/native-wave-synth.md), [Drum](docs/engineering/native-drum.md), [EQ](docs/engineering/native-equalizer.md) |
| Plugin hosting | [Host lifecycle](docs/specifications/11-plugin-hosting.md), [VST3](docs/engineering/vst3-instruments.md) |
| Public API and coverage | [API](docs/specifications/05-universal-api.md), [coverage matrix](docs/engineering/api-coverage.md) |
| Lua scripting | [Guide](docs/engineering/scripting.md), [specification](docs/specifications/12-scripting-runtime.md) (in development) |
| MCP, live session, security | [MCP reference](docs/engineering/mcp.md), [live protocol](docs/engineering/live-protocol.md), [security](docs/specifications/16-security-model.md) |
| Desktop GUI | [Desktop contract](docs/specifications/15-user-interface.md), [workspace design](docs/design/workspace.md), [interactions](docs/design/interaction-model.md), [desktop architecture](docs/engineering/desktop-architecture.md) |
| Build environment, versions | [Environment](docs/agents/environment.md), [versioning](docs/agents/versioning-policy.md) |
| Completion and evidence | [Workflow](docs/agents/workflow.md), [testing](docs/agents/testing.md), [verification records](docs/verification/README.md) |
| Cross-cutting questions | [Wiki](docs/wiki/README.md) (derived, check its sources) |
