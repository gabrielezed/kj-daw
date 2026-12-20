# Documentation policy

Owner direction lives in the Project Vision and primary source. Specifications label the status of each contract, use stable requirement IDs and describe acceptance and unresolved cases. ADRs capture rationale, alternatives and reconsideration conditions. Roadmaps sequence the work. Current state and verification record behavior with reproducible evidence.

When changing code, update the relevant domain document, traceability row and current-state boundary. Keep repository technical content in English and leave primary-source statements in their original language. Move superseded decisions to ADR history rather than editing their historical rationale or retroactively granting owner approval.

The [wiki](../wiki/README.md) contains derived explanations only. Follow the [schema and review cycle](wiki.md). Keep contradictory observations visible with dated sources. Corrections belong beside the affected synthesis and in its maintenance log. Never promote a proposal through a wiki edit.

Agents are the main readers, so context cost and staleness matter more than completeness. [AGENTS.md](../../AGENTS.md) is the single entry point. Facts the build can report live in the [generated state](generated-state.md), which CI checks against the release build. Current state, handoff and active milestone are replaced in place and kept within the word budgets in `tools/check-docs.ps1`. Finished branch logs, dated audits and fully superseded ADRs move to [the archive](../archive/README.md), outside the reading path. The documentation check also rejects references to missing ADRs and repository paths.
