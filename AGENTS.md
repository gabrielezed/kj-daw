# Instructions for KJ coding agents

## Extension boundaries

Generic infrastructure must depend on stable extension contracts, registered descriptors and capability discovery. The project model, commands, queries, storage, audio host, transport, mixer, generic editors and MCP adapter must not embed concrete identities, enumerations, parameters, factories, algorithms, editor layouts or feature inventories for extensible capabilities.

Own concrete instruments, samplers, effects, plugin adapters, generators, presets, scripts, demonstration content and analysis extensions in independent modules or packages. Keep provider implementations, DSP, defaults and optional dedicated editors in those modules. Keep fixtures and experiments isolated, including temporary milestone work. Explicit registration belongs at a composition root. Historical concrete mappings belong in a narrow, versioned compatibility adapter.

Adding a provider to an existing category must require only provider, verification and explicit registration changes. Justify and document genuine contract evolution separately. Verify dependency direction, ownership and extensibility before calling an extension complete. See [ownership and dependencies](docs/agents/architecture.md).

## Full API coverage

KJ is musician-first in its experience and agent-native in its architecture ([owner direction](docs/reference/owner-direction-2026-12-20.md)). Never introduce GUI-only musical functionality. Every meaningful project operation the desktop offers needs an equivalent public operation, and every state it can change needs a complete public read, with preview, atomic transactions, shared undo and redo, persistence and observable results. Devices expose their musical controls and operations through discoverable contracts, never private functions or DSP internals. Exceptions are limited to the [justified categories](docs/specifications/05-universal-api.md#full-api-coverage-invariant) and never weaken a security boundary. A significant feature is not complete without a [coverage assessment](docs/agents/coverage-assessment.md); missing coverage becomes a backlog row, never a silent deferral.

## Working rules

Check the branch, working tree and relevant artifact. Read [current state](docs/agents/current-state.md), [handoff](docs/agents/handoff.md), [active milestone](docs/roadmap/active-milestone.md) and the assigned rows of the [backlog](docs/roadmap/backlog.md). Read the [Project Vision](PROJECT_VISION.md) before designing a feature, then use the [task index](docs/agents/README.md) to select contracts and checks. Owner direction and approved specifications take precedence over ADRs and milestones. Treat implementation and test results as evidence.

- Inspect branch, changes and local artifacts before editing. Preserve owner projects and locally approved artifacts. Read [workspace hygiene](docs/agents/workspace-hygiene.md) before cleanup or fixture runs.
- Follow the canonical [Git workflow](docs/agents/git-workflow.md) for branch reuse, publication, pull requests and integration.
- Model ownership is in `project`. Change entity invariants, validation and format compatibility together. Never derive identity from array positions. Add migrations and old-file fixtures when a previous schema must remain readable.
- Put musical operations in `commands` and register their public semantics in `api`. GUI, scripts, MCP and CLI consume the same operations, and a desktop gesture may only compose public operations. A base revision and failure-atomic state transition are mandatory for persistent mutations. Update [coverage and acceptance](docs/agents/compatibility-acceptance.md) and the [API coverage matrix](docs/engineering/api-coverage.md) for new actions, reads as carefully as writes.
- Respect the [dependency graph](docs/agents/architecture.md). Put devices, framework types and operating-system adapters at the edges. Keep callbacks bounded and allocate, block, load plugins or destroy graph resources off the real-time thread.
- Use the [desktop contract](docs/specifications/15-user-interface.md) when changing UI. Map each active control to a real operation. Verify keyboard interaction, layout and scaling in an isolated runtime and report owner acceptance separately.
- Read [workflow](docs/agents/workflow.md), [testing](docs/agents/testing.md) and [versioning](docs/agents/versioning-policy.md) before claiming completion. Preserve relevant regressions, review the actual diff and attach source revision, configuration, commands, results and artifact SHA-256. Differentiate PASS, FAIL, NOT RUN and BLOCKED.
- Before ending significant work, update affected backlog, feature and API coverage entries, current state and handoff. See [development continuity](docs/agents/development-continuity.md). Use the [wiki index](docs/wiki/README.md) selectively and [reconcile affected pages](docs/agents/wiki.md) as derived knowledge.
- Record changes to module boundaries and persistent/public contracts in [ADRs](docs/decisions/README.md). Request owner approval for changes to product direction, license or fundamental workflows. Use English for repository content, commits and PRs. Communicate with the owner in Italian. Preserve primary-source wording and language.
