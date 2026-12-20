# Change workflow

1. Follow the [Git workflow](git-workflow.md) bootstrap. Inspect active source and relevant acceptance rows. Preserve any failing fixture and artifact before rebuilding. Identify its project/API version.
2. Read the owner direction and smallest relevant domain contract. Record an ADR for a change that affects persistent representations, dependency direction, thread ownership or public semantics.
3. Build the change through its normal client entry point. Implement the musical operation and its complete read in the shared registry first, and let the desktop compose them. Keep transaction failure behavior and action discovery in sync. Add old-format fixtures and failure cases when opening or publishing behavior changes.
4. Run selected tiers and inspect actual outputs. For audio, compare fixture timing and signal values. For UI, independently record rendering, interactions and owner feedback.
5. Record the [coverage assessment](coverage-assessment.md) for any significant feature: desktop behavior, canonical representation, operations and complete reads, headless, live and MCP access, transactions and history, automated verification and justified exceptions. Create backlog rows for every gap.
6. Review the diff, update implementation status and traceability, and record provenance. Changes with an unresolved mandatory acceptance failure stay candidates.
