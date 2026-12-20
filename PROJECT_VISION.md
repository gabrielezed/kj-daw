# KJ Project Vision

**Musician-first in its experience. Agent-native in its architecture.**

## Approved direction

KJ is a native Digital Audio Workstation for musicians, producers, composers, beatmakers and audio engineers. A musician can begin with an empty project and finish an export by composing, arranging, recording, editing, designing sounds and mixing through the desktop workspace. Human and programmatic edits share musical semantics. Projects remain usable when the musician works offline or chooses to work without an agent.

The musician owns the work and the artistic decisions. Experiments produce editable notes, clips, automations, sound and routing, with previews and reversible changes. Checkpoints, comparisons and variants belong to the musician's normal workspace. Agents discover capabilities, reason about a session, write original algorithms, measure results and offer inspectable changes. An agent connection is optional, authorized and provider-independent.

The desktop should reward familiar production skills. Keep time, transport, selection and editing context visible. Use dense, legible controls with consistent gestures, keyboard access and accessible state. The initial theme direction is light with an equivalent selectable dark theme. Hide technical protocol and scripting mechanics in ordinary workflows.

Professional quality requires bounded real-time behavior, reliable saves and recovery, correctly aligned audio, meaningful plugin compatibility and acceptance with realistic sessions. Multicore processing respects signal dependencies and is measured against a serial reference. A successful build, a screenshot, and a device test each answer different questions.

### Owner clarification, 17 December 2026

KJ should combine REAPER's proficiency in multitrack recording, editing, routing, mixing and mastering with FL Studio's proficiency in pattern composition, sequencing, virtual instruments and electronic production. Both workflows belong in one professional application. The owner's hardcore punk and metal mixing and mastering work and electronic and ambient experiments provide representative sessions across genres. This direction concerns function and ergonomics. KJ retains its own visual identity and light theme availability.

### Owner direction, 20 December 2026: agent-native architecture and full API coverage

APPROVED DIRECTION. [Primary source](docs/reference/owner-direction-2026-12-20.md). These principles are permanent project constraints:

- **Full API Coverage is an architectural invariant.** Every meaningful native project operation available to a musician through the GUI has an equivalent programmatic capability: discovery, complete state inspection, creation, modification and deletion, parameters, validation and preview, atomic transactions, undo and redo, persistence, and observation of the resulting musical or audio state. A feature that only works through the desktop is not complete. A capability that can be modified but not fully inspected is incomplete coverage. Exceptions are limited to workspace-local presentation, private implementation details, security-sensitive operations and intrinsically physical interactions, are documented, and never weaken a security boundary. [Contract](docs/specifications/05-universal-api.md#full-api-coverage-invariant)
- **Devices are programmable with musical depth.** Instruments, samplers, effects, analyzers and third-party extensions expose stable musical semantics, not implementation details, with complete parameter contracts and discoverable provider-defined operations where a device does more than set parameters, without breaking ARCH-001. [Provider contract](docs/engineering/device-providers.md#programmability-contract), [ADR-036](docs/decisions/0036-provider-semantic-operations.md)
- **Parity is an acceptance gate.** Every significant feature carries an explicit [coverage assessment](docs/agents/coverage-assessment.md); missing coverage is tracked, never silently deferred.
- **Strategic priorities.** The differentiating goals are first-class roadmap objectives, in this order: (1) complete universal API and MCP coverage; (2) general-purpose musical scripting and a developer-friendly SDK; (3) agent-accessible checkpoints, variants, semantic comparison and combination; (4) revision-scoped audio analysis and feedback; (5) advanced dependency-aware multicore processing; (6) a complete professional DAW without mandatory AI. Scripting lets agents design original musical algorithms and is never reduced to genre generators or rigid macros. The professional mixing, recording, mastering and electronic production objectives remain approved. [Roadmap](docs/roadmap/README.md#strategic-priorities)

The [workspace studies](docs/design/layouts.md), preset names, detailed styling and eventual default theme remain proposals for owner evaluation.

## Scope and anti-goals

The product encompasses linear arrangement, pattern and piano-roll editing, audio capture and editing, instruments, effects, mixing, routing, automation, analysis, export, extension and semantic versioning. The core creative mechanisms are general musical primitives and scripting. Text-to-song generation, mandatory coding or agent use, provider-specific workflows, hardcoded musical generators and permanent demo interfaces fall outside the product definition.

## Status and authority

| Label | Meaning |
| --- | --- |
| APPROVED DIRECTION | Owner direction that constrains design and implementation |
| PROPOSAL | Concrete option pending evaluation or approval |
| OPEN DECISION | Choice with named evidence or owner approval still required |
| EXPERIMENTAL PROTOTYPE | Isolated trial with exit criteria and no automatic adoption |
| IMPLEMENTATION STATUS | Observed behavior with a source and verification record |

The [unaltered owner dossier](docs/reference/DAW_Project_Vision.md) is the primary source. Its three original statements have priority over earlier assistant proposals. This charter and approved owner decisions govern specifications. Approved specifications govern ADRs and implementation plans. Code and tests provide evidence for the [current state](docs/agents/current-state.md).

Agents may make reversible technical choices and record them in ADRs. Changes to product identity, musician-first operation, full API coverage, semantic history, core product scope or licensing require explicit owner approval. Evaluate prototypes against a stated question, fixture and exit criterion before integrating them. Incremental delivery may change sequence and timing while preserving the product scope.
