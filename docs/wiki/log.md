# Knowledge maintenance

## 2026-12-17

- Ingested [owner direction](../../PROJECT_VISION.md) including the December 17 clarification, separate from [preset proposals](../design/layouts.md). Compiled ten [questions](README.md) against integrated 66e72f2. Compared implementation paths with clean e811f2a, identical under apps, modules, providers and tests. The new clarification and audit accompany this checkpoint.
- Reconciled [handoff](../agents/handoff.md) and milestone with merged PR 11. Earlier draft references in dated evidence retain their historical meaning.
- Update example. The [desktop foundation](../engineering/desktop-architecture.md) described limited mono export. Traced desktop publication to [production export](../engineering/production-export.md), checked [kernel](../../modules/audio/render.cpp) and [WAV results](../verification/windows-production-export.md), corrected the report and narrowed [render](render.md) and [evidence](evidence.md) to distinguish legacy mono. Rechecked plugin and loop exclusions against [interactive verification](../verification/windows-vst3-instruments.md).
- Corrected the last-clip-only claim in [timing maps](../engineering/timing-maps.md) after checking playback_extent and prepared tails against the production profile. Clarified bracketed gesture eligibility in [instruments](instruments.md).
- [Selective queries](../agents/wiki.md) checked against ADRs and profiles. Open dependency tension between the routing recommendation and incomplete RT-001 remains explicit in [evidence](evidence.md).
- Lint PASS on Windows PowerShell Core 7 via pwsh -File tools/check-wiki.ps1 after resolving three links to in-progress design files. Ten headers and 757 local link paths checked. Isolated negative cases rejected malformed ID, missing scope or sources, duplicate title and orphan. Manual review scoped to the claims above. No application suite rerun.
