# Development continuity

Git owns engineering memory. Start with repository status, the [generated state](generated-state.md), the [current state](current-state.md), [handoff](handoff.md), active milestone and relevant backlog tickets. Read the charter and the smallest applicable contracts before editing. Owner evidence is a report to reproduce. Record observed behavior, artifact identity, reproduction steps and confirmed causes separately from hypotheses and automation.

| Record | Canonical responsibility |
| --- | --- |
| [Git workflow](git-workflow.md) | Branch, checkpoint, PR and integration policy |
| [Vision](../../PROJECT_VISION.md) and [specifications](../specifications/README.md) | Product direction and expected behavior |
| [ADRs](../decisions/README.md) | Accepted architectural choices and alternatives |
| [Roadmap](../roadmap/README.md) and [active milestone](../roadmap/active-milestone.md) | Sequence of increments and current acceptance gate |
| [Backlog](../roadmap/backlog.md) | Assignable work, remaining steps and dependencies |
| [Feature matrix](../engineering/feature-matrix.md) and [API coverage](../engineering/api-coverage.md) | Observed availability and access paths |
| [Verification](../verification/README.md) | Commands, tested artifacts and evidence |
| [Handoff](handoff.md) | Ordered next work and exact restart point |

Update the assigned backlog rows, affected capability/coverage entries, milestone, current state and handoff before ending significant work, including failed builds and blocked checks. Use links instead of copying specifications. Keep IDs stable when splitting or deferring work. DONE requires the cited acceptance, including a [coverage assessment](coverage-assessment.md) for significant features. An implementation awaiting a check is VERIFY, and a known partial implementation is PARTIAL. The handoff describes the current baseline only. Git and evidence records retain history.

For significant changes, [reconcile](wiki.md) only affected [knowledge](../wiki/README.md) with the actual diff and evidence. Mark unresolved drift and log the review. The handoff remains the restart point.
