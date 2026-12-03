# ADR-011 Immutable offline audio jobs

**Status:** Implemented for the reference renderer and the Windows live session.

## Context

An authorized client needs a reproducible signal from a committed revision or a proposed transaction. Session owns the validated musical state, and the device callback owns the currently prepared playback plan. Jobs must survive normal editing while staying bounded and disposable.

## Decision

The live gateway binds a render to its grant, session and expected revision on control. Candidate submission obtains the immutable result of canonical preview and assigns an independent candidate ID. The audio target owns a single cancellable worker, bounded job records, PCM reservations, synthesis and DSP. The worker takes immutable project and PCM handles and consumes no workspace state. The live edge serializes only metadata and aggregates. The Python adapter translates the existing protocol and never performs DSP.

Admission receipt sequencing is independent of musical mutations and transport. Ownership is per grant, and authority loss drops active and retained work. PCM lifetime is accounted for across render results and admitted analysis. The existing GUI/headless file sink remains a separate publication boundary.

## Alternatives and follow-up

Synchronous IPC would hold the single control mailbox for processing. One thread per request would require a separate concurrency and scratch budget. Analyzing the live output would entangle reference evaluation with device, playback and musical state. Temporary WAVs would introduce filesystem ownership and cleanup for an otherwise in-memory path. Keep the single worker until measured workflows need greater concurrency. Durable export, shared results and other renderer backends require their own contracts.

See the [engineering contract](../engineering/render-analysis.md) for wire and algorithm details.
