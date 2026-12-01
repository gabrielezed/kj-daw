# ADR-004 Audio domain and host boundary

**Status.** Reference renderer accepted. Live graph and hosting proposed.

**Context and constraints.** Audio callback deadlines depend on the signal graph. Native plugins may have independent latencies and failure modes.

**Alternatives and decision.** Keep offline render independent of UI and build a serial reference before device scheduling. Publish prepared graphs at block boundaries. Evaluate a KJ graph, Tracktion graph reuse and a mapped Tracktion Edit. Evaluate native adapters for VST3, CLAP and AU, with scanner isolation first and optional render isolation measured separately.

**Consequences, risks and verification.** Independent core allows timing tests before devices. Native host and parallelism add ABI, state, deadline and recovery risks. Reconsider after license clearance, known-value latency fixtures, device deadline measurements and repeatable missing-plugin restore. [Graph contract](../specifications/10-processing-graph.md)
