# ADR-001 Build, framework and distribution

**Status.** Accepted for C++20 and CMake/Ninja. The licensing decision was resolved by [ADR-006](0006-agpl-licensing.md). Desktop framework validation remains open.

**Context and constraints.** Native desktop and audio require performant platform adapters, reproducible Windows builds and clear redistribution terms. At the time of this decision, KJ carried a GPLv2 license file.

**Alternatives and decision.** Use C++20 and CMake 3.24 presets with pinned Catch2 for test builds. Evaluate C++23 where it measurably simplifies contracts. Prefer JUCE for native desktop and device adapters with custom KJ components for arrangement and mixing. Keep toolkit dependencies outside the core and withhold linked desktop adoption pending a valid license path. Alternatives include full Tracktion reuse or a split native widget/audio stack. [Framework and licensing evaluation](../engineering/frameworks.md)

**Consequences, risks and verification.** The current core and CLI compile independently. JUCE could reduce platform work but requires distribution and platform toolchain validation. Reconsider after owner licensing direction and an isolated device/DPI spike with a pinned version.
