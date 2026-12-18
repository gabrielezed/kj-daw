# ROUTE-001 Serial stereo routing

**VERIFY.** [PR #12](https://github.com/gabrielezed/kj-daw/pull/12) merged at e98edc2. The separate routing branch implements [ADR-024](../decisions/0024-serial-routing.md), format 8 and additive API 1 discovery. Review [technical evidence](../verification/windows-routing.md) before considering integration.

[Owner acceptance](../verification/owner-acceptance.md) remains open for routing and PLUGIN-001 VERIFY. RT-001 stays PARTIAL for cross-endpoint endurance, physical underruns, audible transitions and dynamic timing. See [handoff](../agents/handoff.md).

Next priority after authorized routing integration and verified main is [UX-001](backlog.md) on a dedicated branch. Keep the redesign outside PR #13.
