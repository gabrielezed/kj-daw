# ADR-003 Commands, atomic state and storage

**Status.** Accepted for the baseline.

**Context and constraints.** Human and agent edits need one mutable authority, error contracts and recoverable storage. Early storage architecture must be inspectable and testable.

**Alternatives and decision.** Use typed commands plus a text adapter, immutable snapshots, copy-validate-publish and optimistic revision checks. Alternatives include event sourcing, granular locks or edit-in-place inverse operations. Use a strict versioned text codec and same-volume replacement over toolkit XML or a database for the current slice.

**Consequences, risks and verification.** Copies and bounded history simplify rollback at the cost of memory and serialized write work. Save publication avoids direct truncation and is distinct from full crash durability. Verify stale writers, rollback, undo, exact reopen and failure injection. Reconsider structural sharing and indexes after scaling measurements. Add writer ownership, recovery and migration before supporting parallel file edits or complex assets.
