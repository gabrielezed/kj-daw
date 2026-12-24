# Coverage assessment

Acceptance gate for the [Full API Coverage invariant](../specifications/05-universal-api.md#full-api-coverage-invariant), approved by the owner on [December 20, 2026](../reference/owner-direction-2026-12-20.md). A significant feature is any change that adds or alters a musical action, persistent state, device control or observable result. It is not complete, and cannot leave VERIFY for DONE, until this assessment is recorded in its pull request and every gap it finds has a backlog row.

## Questions to answer

Answer each line with the operation or query name, the evidence, or `NA` with a reason. Copy the table into the pull request under **Coverage assessment**.

| Dimension | Question |
| --- | --- |
| Desktop | Which controls, menus, shortcuts and gestures does the feature add or change? Which public operations does each one compose? |
| Canonical representation | Which project entities and fields hold the state? Format version and migration? |
| Operations | Which registered operations create, modify and delete it? Are units, bounds, defaults and errors in discovery? |
| Reads | Which query returns every persistent field the feature can change, at a pinned revision? A write without a complete read is a gap. |
| Headless | Is the operation and the read available through `kj-headless` where it applies? |
| Live session | Is it reachable through the live gateway with the right scope? |
| MCP | Does the adapter discover and execute it dynamically, without a feature-specific tool or code change? |
| Transactions and history | Preview equals commit? Failure-atomic? One undo step per batch, shared with the desktop? Persisted and reopened identically? |
| Observation | How can an agent verify the musical or audio result (query, render, analysis)? |
| Devices | For a provider: does every parameter meet the [programmability contract](../engineering/device-providers.md#programmability-contract)? Are higher-level device operations discoverable ([ADR-036](../decisions/0036-provider-semantic-operations.md))? |
| Automated verification | Which unit, contract, headless, live or MCP checks exercise it, and where do they run? |
| Exceptions | Which parts stay local, and which justified category applies: workspace presentation, private implementation detail, security-sensitive operation or physical interaction? |

## Rules

- A desktop action may only compose registered operations. Any desktop step that changes the project outside the registry (a local command with no wire decoder, a composite that admits new media, a computed value the agent cannot obtain) is a gap unless it is a listed exception.
- Reads count as much as writes. Every persistent field an operation writes must appear in a public read.
- Do not weaken a security boundary for coverage. Local file selection, plug-in scanning and code loading stay local unless a separate authority contract approves remote access.
- Record each gap in the [backlog](../roadmap/backlog.md) with priority and in the [API coverage matrix](../engineering/api-coverage.md). Partial coverage is PARTIAL, never DONE.
- Prefer generic contracts. Do not add a provider identity, parameter inventory or feature-specific tool to the API registry, the live gateway or the MCP worker to reach coverage.

## Automated checks

`ctest -L contract` runs `[coverage]` in `tests/unit/coverage.cpp`. It checks that every registered device parameter publishes identity, label, type, unit, range, resolution and default through discovery, is writable through `devices.set-parameter` and readable through the public instrument state, and exercises the Sampler as the reference provider. The headless workflow checks that discovery declarations match the supported command variants, and the registry's `static_assert` keeps every command variant either registered or explicitly local. The Windows `assets_workflow.py` MCP run covers the complete Sampler configuration, validation, candidate render, commit, undo, redo, desktop save and reopen, and the full audio item read.

The worker test `TestDesktopInventory` runs the MCP route builder over the desktop's live method table in `LiveMethods.hpp` and compares it with the list shipped in the worker; an unreadable or duplicate method, a session method without a bootstrap route or a clashing tool fails. The state generator lists the resulting tools, and Windows conformance compares them with a real desktop after approval. Registry operations need no entry: the worker discovers them and sends them through transactions. The Windows `assets_workflow.py` run then gives the project one of every persistent entity, has the desktop save it and compares every stored record field with the MCP reads at the same revision (`tests/mcp/field_coverage.py`); an unknown record type, a changed field count or a stored value missing from the reads fails, and the few exemptions are listed with their reason. `tools/generate-agent-state.ps1` writes the [desktop action manifest](../engineering/desktop-actions.md): every command type the desktop constructs, per source file, with the public operation it maps to. Generation, and so CI, fails when the desktop constructs a command that has no registered operation and is not one of the listed justified local commands.

For durable musical history, run [the independent history workflow](../verification/windows-musical-history.md). Check the history token separately from the musical revision, and compare the preserved mix after reauthorization and reopen.
