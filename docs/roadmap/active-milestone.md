# Full API coverage and musical history

**API-008 · VERIFY.** [PR #35](https://github.com/gabrielezed/kj-daw/pull/35) integrated API-COV-001 and API-006 at ced51b0. Check [Windows musical history](../verification/windows-musical-history.md) and the [authority contract](../decisions/0037-live-musical-history.md) before owner integration. **API-007 · DONE.** `audio-regions.glue` renders, admits and swaps items in one command ([ADR-038](../decisions/0038-host-rendered-derived-media.md)); Alt+G composes it; integrated in #42. **API-009 · DONE** in #44. **DEVICE-001 · DONE** in #45 ([ADR-039](../decisions/0039-device-parameter-semantics.md), accepted). **DEVICE-002 · VERIFY** in #47: device rules apply once to the final state of each batch. [ADR-036](../decisions/0036-provider-semantic-operations.md) accepted by the owner, unblocking API-010 next in the [remediation sequence](README.md#coverage-remediation-sequence).

## Retained acceptance gates

**VERIFY · REQ-01, REQ-03, QA-001.** Owner-authorized [PR #13](https://github.com/gabrielezed/kj-daw/pull/13) integrated ROUTE-001 at 0ca9d30. PR #14 integrated [Production and Mixing](../design/workspace.md) before further engine expansion. Both share the running session and native editor ownership. Compare [Windows results](../verification/windows-workspace.md) with the same project and scale.

[MIX-002 Windows checks](../verification/windows-mix-foundation.md) cover master-only save protection. The [transport contract](../decisions/0031-serial-compensation-proposal.md) is accepted and [phase 1](../verification/mix-002-compensation.md) is implemented.

Keep owner visual and musical acceptance open. QA-001 still needs physical keyboard, mixed-DPI and assistive technology coverage. ROUTE-001 and PLUGIN-001 remain VERIFY and RT-001 remains PARTIAL. See [handoff](../agents/handoff.md).

Owner follow-up on ed4982c extends UX-001 to named tracks and subtracks, bottom transport and a floating rack. AUDIO-001 is PARTIAL for whole-file [WAV placements](../decisions/0025-track-lanes.md). Recording remains open.

UX-001 and ASSET-001 now include editable transport BPM, multi-format import and full-song [Windows checks](../verification/windows-workspace.md#inline-bpm-and-full-song-import). Review exact restoration and alignment with owner files.
