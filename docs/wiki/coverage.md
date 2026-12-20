# Can an agent do everything the desktop does?

- ID: coverage
- Category: review
- Scope: Full API coverage of desktop operations, reads and device controls
- Reviewed: b1fec5aa0fd391a1db218a954412c4197c60a605
- Implementation: partial
- Evidence: [Windows history and sampler checks](../verification/windows-musical-history.md) cover the independent client.
- Sources: [Owner direction](../reference/owner-direction-2026-12-20.md), [invariant](../specifications/05-universal-api.md#full-api-coverage-invariant), [registry](../../modules/api/api.cpp), [gateway](../../modules/ui/core/LiveSession.cpp), [Sampler](../../providers/native/sampler/sampler.cpp)
- Related: [Clients](clients.md) · [Providers](providers.md) · [Direction](direction.md)
- Limits: Derived summary of one audit. The backlog and coverage matrix decide scope and status.
- Open: Which desktop composites will a mechanical action manifest (API-012) find that the manual audit missed?
- Currency: current

## Explanation

Mostly, and the exceptions are now named. The owner made full API coverage a permanent constraint on December 20, 2026: a desktop feature is incomplete until an agent can discover it, read its whole state, preview, commit, undo, persist and observe it. Workspace presentation, private implementation details, security-sensitive local authority and physical input are the only accepted exceptions.

At review, every desktop musical action composed registered operations except Glue Items, which admitted rendered media through a local command, and Normalize Items, which read a peak cache that no public query exposed. API-009 now reports item and asset `levels`, including the take gain Normalize would set. Desktop, CLI, live and MCP now share [checkpoint and variant storage](../decisions/0037-live-musical-history.md). API-008 grants history separately from ordinary edits. The audio item read lacked fades, properties, groups and takes until API-006. API-007 registers `audio-regions.glue`: the host renders and admits the glued audio inside one command ([ADR-038](../decisions/0038-host-rendered-derived-media.md)), and Alt+G composes it.

The Sampler is fully programmable through generic descriptors: 21 parameters and one audio binding, with frame-exact windows through `100 × frame / frames`. Since DEVICE-001 descriptors also say what each parameter does, when it acts, which cross-field rules apply and whether it can be automated ([ADR-039](../decisions/0039-device-parameter-semantics.md)). Operations beyond parameter writes are declared by the provider ([ADR-036](../decisions/0036-provider-semantic-operations.md)): mutations run through `devices.invoke` and `inserts.invoke` transactions; queries are one read through the CLI, the live `devices.query` method and MCP `kj_query` (API-011). The Sampler detects and matches its root note this way.
