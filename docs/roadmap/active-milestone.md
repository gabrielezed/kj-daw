# PLUGIN-001 Interactive Windows VST3 instruments

**VERIFY.** [PR #11](https://github.com/gabrielezed/kj-daw/pull/11) merged into main at 66e72f2. The [design study](../design/layouts.md) informs ROUTE-001 without opening implementation. [Clean e811f2a evidence](../verification/windows-vst3-instruments.md) covers controlled live response, rollback, independent rendering and original FabFilter One interaction. [ADR-023](../decisions/0023-vst3-instrument-admission.md) defines the acknowledgement contract. Project format 7 and API 1 remain in use.

[Owner acceptance](../verification/owner-acceptance.md) remains deferred. RT-001 stays PARTIAL for cross-endpoint endurance, physical underruns, audible transitions and dynamic timing. ROUTE-001 remains PLANNED until owner-authorized integration of [PR #12](https://github.com/gabrielezed/kj-daw/pull/12) and verification of integrated main. See [handoff](../agents/handoff.md) and [backlog](backlog.md).
