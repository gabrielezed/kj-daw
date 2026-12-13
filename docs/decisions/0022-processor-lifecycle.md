# ADR-022 Processor ownership and cooperative close

Accepted for RT-001. Supersedes the admission boundary of [ADR-021](0021-retained-processors.md). Its scheduling, limits, alignment and excerpt rules continue to apply.

A preparation or render worker could wait for desktop dispatch while the closing desktop joined that worker. Reclaiming a plan on control also ran arbitrary provider teardown there. The original fixture needed neither owner dispatch nor delayed release. A separate worker alone preserves the circular wait. Detaching one loses the lifetime guarantee for state and descriptors.

Use one [processor domain](../engineering/processor-lifecycle.md) per transport. Providers declare stage affinity through device contracts. Audio owns reservations, dispatch and release, and the desktop services owner work while draining producers. The release slot follows the instance through preparation failure, hazard-protected publication and final use. The domain outlives every borrowing job. Registration stays in composition roots. No OS, plugin ABI or editor dependency enters the model.

Preparation, preview and transport observations are transient. Capture withdraws processing and produces validated state for a future revision-checked transaction. It grants no write authority. No project migration, operation addition or new grant is required.

[Windows evidence](../verification/windows-processor-lifecycle.md) admits the first concrete instrument adapter for implementation. It does not certify external code. Revisit isolation for untrusted or non-returning operations, long mandatory owner calls or dynamic unloading. Require real editor shutdown and restoration evidence in PLUGIN-001.
