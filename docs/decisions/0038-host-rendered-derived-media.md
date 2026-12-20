# ADR-038 | Host-rendered derived media for public commands

Status: accepted by the owner on 20 December 2026, implemented for API-007, pending Windows CI. Extends [ADR-034](0034-item-takes.md) and the [Full API coverage invariant](../specifications/05-universal-api.md#full-api-coverage-invariant).

## Context

Glue Items renders audio items into a new immutable asset and replaces them with one item. Until API-007 the desktop did this in three steps: it rendered with `glue_regions`, admitted the result through the local `AdmitAudioAsset` command, then amended the undo step with the swap. `AdmitAudioAsset` carries a decoded media handle and has no wire decoder, so no client could glue. Opening asset admission to remote clients would let them write arbitrary media into the project store. The commands module may link only the project model, so it cannot render audio itself.

## Decision

Register `audio-regions.glue regions:audioRegionIds`. A client names one to 1,024 distinct items on one track. The host renders them from loaded project audio, admits the result and swaps the items in one failure-atomic command. The new item starts at the earliest item start, at offset 0, and spans the rendered frames. The new asset is named after the first item's asset with the suffix " (glued)". One command touches one track; a batch can glue several tracks as one undo step.

Rendering is injected. `Session` takes an optional `MediaServices` value whose `glue` function receives the candidate project and the picked items and returns derived content and its start. The composition target `kj_media_services` implements it with the existing `glue_regions` renderer and `AssetMedia::create`. The headless tool, the desktop and the tests pass that implementation; a `Session` without it rejects glue with `invalid`. The commands module keeps its dependency boundary, which [the extension boundary check](../../cmake/ExtensionBoundaries.cmake) enforces for the new target.

Preview renders into the candidate only; nothing is written to the object store until the musician or a client saves. Commit and live receipts report the new asset in `createdAssets`, beside `created`, `createdSources` and `createdTiming`. Desktop Alt+G sends one glue command per selected track in one batch, so the GUI composes the public operation and no longer uses local admission.

## Consequences

Remote clients can glue without remote file access or arbitrary media admission: the only audio they can create is derived deterministically from audio already in the project. The render runs on the gateway's control thread and is bounded by the asset size limit, the batch limit and the item count. Large glues can approach the IPC wait budget, as other synchronous edits do. Items on several tracks need one command per track. Glue of items with unavailable media, mixed sample rates or results above the asset limit fails without changing the session. Undo keeps asset identity allocators, so a redone glue restores the same asset ID.

The same injection point can serve later derived-media operations such as consolidation or bounce in place without widening the commands module.
