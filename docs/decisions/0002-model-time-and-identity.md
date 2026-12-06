# ADR-002 Canonical model, time, IDs and dependencies

**Status.** Accepted for the baseline. [ADR-014](0014-project-timing-maps.md) implements time maps. Branch-safe identity is open.

**Context and constraints.** A stable musical model must support temporal and identity semantics across storage, editing and future agents. The GUI and plugin stack must not own that model.

**Alternatives and decision.** Prefer KJ values and typed project-scoped IDs over toolkit trees or array indices. Use 960 integer ticks per quarter with typed sample frames instead of a fixed editing grid or floating beats. A rational time representation could preserve additional subdivisions; adding it now would complicate format and arithmetic. Use acyclic foundation/project/client dependencies documented in the [module graph](../agents/architecture.md).

**Consequences, risks and verification.** Vector storage gives deterministic order and simple snapshots at a linear lookup cost. Some tuplets require rounding at 960 PPQ. IDs remain stable across reopen and move, with a durable watermark. Independent branch allocation can collide. Verify time bounds, duplicate IDs and moved clips. Reconsider indexes, higher-resolution time/migration and project namespaces before persistent branching or capture.
