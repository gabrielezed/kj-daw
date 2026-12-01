# ADR-006 Adopt AGPLv3 for KJ

**Status.** Owner approved on 2026-12-01.

**Context and constraints.** KJ previously carried a GPLv2 license file. The preferred desktop framework candidate, JUCE 8.0.13, offers AGPLv3 and a commercial EULA. The project owner approved changing KJ's license to align with JUCE.

**Alternatives and decision.** License KJ under AGPL-3.0-only. This follows the AGPLv3 open-source option offered by JUCE. Keeping GPLv2 with a different framework or negotiating commercial terms for JUCE would require a separate integration path.

**Consequences, risks and verification.** The current repository includes the [unmodified GNU license text](../../LICENSE), and KJ's licensing grant is stated in the [README](../../README.md). Historical commits and prototype artifacts remain under their original terms. A linked build still requires a review of the pinned JUCE modules, third-party notices and distribution obligations. Verify the pinned license and selected component list before adding JUCE. Revisit this decision if downstream requirements or dependency terms change.
