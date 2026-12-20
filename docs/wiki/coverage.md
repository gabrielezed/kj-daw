# Can an agent do everything the desktop does?

- ID: coverage
- Category: review
- Scope: Full API coverage of desktop operations, reads and device controls
- Reviewed: 79bfdad6d7653d4d3591a16c77c888cc52321d7d
- Implementation: partial
- Evidence: NOT RUN on Windows for the extended MCP sampler and item-read workflow; `[coverage]` contract tests passed on Linux release at review. See the [audit](../engineering/api-coverage.md#full-coverage-audit-december-20-2026).
- Sources: [Owner direction](../reference/owner-direction-2026-12-20.md), [invariant](../specifications/05-universal-api.md#full-api-coverage-invariant), [registry](../../modules/api/api.cpp), [gateway](../../modules/ui/core/LiveSession.cpp), [Sampler](../../providers/native/sampler/sampler.cpp)
- Related: [Clients](clients.md) · [Providers](providers.md) · [Direction](direction.md)
- Limits: Derived summary of one audit. The backlog and coverage matrix decide scope and status.
- Open: Which desktop composites will a mechanical action manifest (API-012) find that the manual audit missed?
- Currency: current

## Explanation

Mostly, and the exceptions are now named. The owner made full API coverage a permanent constraint on December 20, 2026: a desktop feature is incomplete until an agent can discover it, read its whole state, preview, commit, undo, persist and observe it. Workspace presentation, private implementation details, security-sensitive local authority and physical input are the only accepted exceptions.

At review, every desktop musical action composed registered operations except Glue Items, which admits rendered media through a local command (API-007), and Normalize Items, which reads a peak cache that no public query exposes (API-009). Checkpoints and variants work in the desktop and `kj-headless` but not over the live gateway or MCP (API-008). The audio item read lacked fades, properties, groups and takes until API-006.

The Sampler is fully programmable through generic descriptors: 21 parameters and one audio binding, with frame-exact windows through `100 × frame / frames`. What descriptors do not yet say is why a parameter matters, which other parameters it depends on, which cross-field rules apply and whether it can be automated (DEVICE-001). Operations beyond parameter writes wait for the generic mechanism proposed in [ADR-036](../decisions/0036-provider-semantic-operations.md).
