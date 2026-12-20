# Owner direction of December 20, 2026: agent-native architecture and full API coverage

Primary source. The owner's text is reproduced below without changes, in its original language. The [Project Vision](../../PROJECT_VISION.md) summarizes it as approved direction; this record keeps the wording.

---

KJ — Agent-Native Architecture and Full API Coverage Mandate

1. Approved owner direction

The owner approves the supervisory architectural review and explicitly authorizes the following principles as permanent project constraints.

KJ must remain musician-first in its experience and agent-native in its architecture.

Recent development has significantly expanded conventional DAW functionality. However, the project's original differentiating goals must not become secondary to conventional DAW feature development.

Re-read:

* `AGENTS.md`
* `PROJECT_VISION.md`
* `docs/reference/DAW_Project_Vision.md`
* Existing architecture, specifications, ADRs, roadmap and LLM Wiki
* The current implementation of the universal API, command system, providers and MCP adapter

The owner's original statements remain authoritative.

2. Establish Full API Coverage as an architectural invariant

Every meaningful native project operation available to a musician through the GUI must have an equivalent programmatic capability.

This includes, where applicable:

* Discovery and introspection.
* Complete state inspection.
* Creation, modification and deletion.
* Parameter manipulation.
* Validation and preview.
* Atomic transactions.
* Undo and redo.
* Persistence.
* Observability and verification of the resulting musical or audio state.

A feature is not technically complete merely because it works through the desktop.

A capability that can be modified but cannot be fully inspected programmatically constitutes incomplete API coverage.

Document justified exceptions for workspace-local presentation, private implementation details, security-sensitive operations and intrinsically physical interactions.

Security boundaries must not be weakened to achieve coverage.

3. Extend the principle to every device provider

KJ's extensibility must also apply to the internal musical capabilities of instruments, samplers, effects, analyzers and future third-party extensions.

An agent must be able to discover and manipulate a device with the same meaningful depth available to a musician.

Every exposed mutable parameter must provide:

* Stable identifier.
* Human-readable name and semantics.
* Data type.
* Current and default values.
* Valid range.
* Unit and resolution.
* Enumeration choices where applicable.
* Validation constraints.
* Relevant parameter dependencies.
* Automation support and limitations.

Where a device supports meaningful operations beyond individual parameter changes, those operations must also be programmatically accessible through a discoverable contract.

Do not reduce device programmability to assigning a provider and writing a few generic parameter values.

Conversely, do not expose private C++ functions, mutable DSP internals or unrestricted code invocation merely for the sake of coverage.

Expose stable musical semantics, not implementation details.

4. Provider-defined semantic operations

Investigate and specify a generic architectural mechanism through which device providers may declare their own meaningful operations.

A provider-defined operation should describe:

* Stable operation identity.
* Typed arguments and results.
* Musical meaning.
* Preconditions and validation.
* Applicable device instance.
* Required permissions.
* Preview and transaction semantics, where applicable.
* Failure behavior.
* Undo and persistence requirements.

The universal API and MCP adapter should discover these capabilities dynamically.

Preserve ARCH-001:

* No concrete sampler, synthesizer or effect identities embedded in generic core modules.
* No provider-specific algorithms in the API registry or MCP adapter.
* No requirement to modify the core merely to register another provider with an existing capability type.

A separate MCP tool for every parameter is not required. Generic discovery and typed operation invocation are preferable to an unbounded static tool inventory.

5. Native sampler as the first reference case

Review the recently expanded native sampler and ADR-035.

Verify programmatic coverage of every existing control, including:

* Audio asset binding.
* Sample start and end.
* Root note.
* Transposition and fine tuning.
* Key tracking.
* Reverse.
* Fades.
* Playback modes.
* Loop boundaries and crossfade.
* ADSR.
* Velocity sensitivity.
* Slices.
* Interpolation.
* Output level.

An agent must be able to construct, inspect, modify, preview, render and restore a complete sampler configuration without simulating GUI interaction.

Evaluate meaningful higher-level operations such as setting a sample window using exact source-frame coordinates or atomically configuring interdependent loop boundaries.

Reuse existing parameter transactions where sufficient. Introduce provider-defined semantic operations only where they offer genuinely distinct functionality.

Future sampler capabilities, including transient slicing, root-note detection, filters, choke groups and stereo processing, must follow the same architectural principle when implemented.

Do not claim these future capabilities already exist.

Extend the independent MCP sampler workflow to exercise its new parameters, validation, candidate rendering, commit, undo and persistence.

6. Audit accumulated GUI/API/MCP discrepancies

Perform a systematic review of recently introduced features against the original Full API Coverage requirement.

A preliminary supervisory review identified the following areas:

* `routing.list` does not appear to expose complete audio-region state, including fades, item properties, take gain, item groups and alternate takes.
* Glue Items appears to use a desktop-specific workflow without an equivalent complete public operation.
* Musical checkpoints and variants have desktop and CLI support but lack equivalent live API and MCP access.
* Sampler parameter coverage exists through generic discovery, but advanced end-to-end verification remains incomplete.

Verify these findings against the current source rather than treating them as established without inspection.

Audit reads as carefully as writes.

Classify discrepancies according to their architectural significance, security implications and implementation priority.

Record confirmed gaps in the existing backlog and coverage matrix.

7. Make feature parity a development acceptance gate

Update the canonical repository constraints so that future engineering agents cannot inadvertently introduce GUI-only musical functionality.

For every significant feature, require an explicit coverage assessment addressing:

* Desktop functionality.
* Canonical project representation.
* Public operation and query coverage.
* Headless access where applicable.
* Live session access.
* MCP discovery and execution.
* Transaction and history behavior.
* Automated verification.
* Justified exceptions.

Missing coverage must be explicitly tracked rather than silently deferred.

Integrate this requirement into the existing definition of completion, architecture, development workflow and verification policy.

Where practical, propose automated checks that detect discrepancies between registered capabilities, public discovery and supported operations.

8. Restore the original strategic priorities

Preserve the following differentiating goals as first-class roadmap objectives:

1. Complete universal API and MCP coverage.
2. General-purpose musical scripting and a developer-friendly SDK.
3. Agent-accessible musical checkpoints, variants, semantic comparison and combination.
4. Revision-scoped audio analysis and feedback.
5. Advanced dependency-aware multicore audio processing.
6. A complete professional DAW experience without mandatory AI.

The scripting environment must enable agents to design original musical algorithms. It must not be reduced to predefined genre generators or a collection of rigid macros.

Use the existing project architecture to evaluate a genuine computational environment. Do not prematurely choose a new language or runtime without an engineering rationale.

Retain the professional mixing, recording, mastering and electronic production objectives already approved by the owner.

9. Update the canonical repository knowledge

Integrate these approved principles within the existing documentation hierarchy.

Update, as appropriate:

* `AGENTS.md`
* `PROJECT_VISION.md`
* Architecture documentation.
* Universal API specification.
* Provider and extension contracts.
* Development and verification policies.
* API coverage and feature matrices.
* Roadmap and backlog.
* Relevant LLM Wiki pages.

Avoid competing sources of truth and unnecessary documentation duplication.

The LLM Wiki remains derived engineering knowledge, not the authority that defines project constraints.

Preserve historical decisions and record any superseding decisions explicitly.

10. Scope and delivery

The immediate objective is to formalize these approved architectural constraints and perform a source-grounded coverage audit.

Do not attempt to implement the entire scripting runtime, multicore engine, advanced sampler or all missing API capabilities in one uncontrolled increment.

Implement narrowly scoped verification improvements where appropriate and organize larger changes into reviewable follow-up milestones.

Respect existing branch ownership, repository governance and integration requirements.

Conclude with an Italian report summarizing:

* Architectural constraints introduced.
* Confirmed API and MCP coverage.
* Existing device programmability.
* Identified discrepancies.
* Sampler coverage and verification results.
* Recommended sequence of remediation.
* A prioritized roadmap aligned with the original project vision.

Keep repository documentation, source comments, commits and PR content in English.
