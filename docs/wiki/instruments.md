# When can an editor gesture keep the playing schedule?

- ID: instruments
- Category: system
- Scope: Windows x64 VST3 trust and state transitions
- Reviewed: e76c0cc38ed033eb5be71890da3372f1bc02939f
- Implementation: partial
- Evidence: [December 15 fixture and FabFilter One](../verification/windows-vst3-instruments.md) distinguish measured preview from original-editor interaction.
- Sources: [Scanner](../../providers/vst3/scanner.cpp), [adapter](../../providers/vst3/host.cpp), [ADR-023](../decisions/0023-vst3-instrument-admission.md)
- Related: [Playback](playback.md) · [Storage](storage.md)
- Limits: Live gesture reuse applies to eligible instruments. Hidden path dependence can defeat replay.
- Open: Which additional instruments serialize deterministic presets and tolerate resets under load?
- Currency: current

## Explanation

Scanning executes code in a resource-limited child with ordinary user permissions. Since [ADR-030](../decisions/0030-automatic-plugin-discovery.md) scanning is automatic and admission happens without a confirmation on first use. Rehash and pin the selected binary, match full class ID and stored digest. An update with the same class may still fail restoration. Preserve its bytes until the matching binary is admitted. No signature or dependency guarantee follows from the hash. See [limits](../engineering/vst3-instruments.md).

1. An independent owner-thread editor works even before notes exist. [Workspace](../../modules/ui/workspace/Workspace.cpp) services bounded notifications. [Transport](../../modules/ui/transport/Transport.hpp) resolves a ready schedule, prepared snapshot, output epoch and track. An opted-in continuous value can reach the live instance at block granularity. During a touched preview activeRevision is zero. Session history still describes committed sound.
2. At gesture end or after quiet for unbracketed edits, flush the presentation preset. Silent actions may need Apply. Commit one checked checkpoint. Never sample evolving live voices. Pending edits can block conflicting writes and renders.
3. Require one unambiguous bracketed gesture with no concurrent writer, open gesture or intervening notification during capture and replay. Unbracketed notifications can trigger capture but cannot authorize reuse. Reject program, structural and metadata changes for this path. For one stable, path-independent automatable control, restore the previous flushed baseline on a private reference, replay the final value and process one private frame. Require full configuration equality and unchanged timing and layout. Only a verified single checkpoint with the same prior prepared project and successful final delivery may advance owner revision and generation without moving the cursor or publishing a replacement.
4. Multiple controls, opaque differences or failed proof require ordinary replacement for accepted changes. Discard, failed capture or return to baseline withdraw touched audio and rebuild from canonical state. A reset can interrupt sustained voices. Mixer republication alone cannot certify an edit.

[Retained effects](../decisions/0029-processor-effects.md) follow a separate path. The editor processes tapped input independently and a checkpoint prepares a replacement.
