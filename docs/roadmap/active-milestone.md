# INST-001 and MIX-001 Native instruments and stereo mixing

**Status: VERIFY.** [PR #6](https://github.com/gabrielezed/kj-daw/pull/6) integrated TIME-001 at `96fd333c5428a7cd13a5818153e497524ade6b23`. The production increment uses `codex/native-instruments-mixer` and [draft PR #7](https://github.com/gabrielezed/kj-daw/pull/7). [Windows candidate evidence](../verification/windows-native-production.md)

INST-001 establishes typed instrument slots, Reference Sine compatibility and Poly Synth. MIX-001 adds stereo track processing, master gain, mixer and meters, WAV and per-channel audio feedback. [Production contracts](../engineering/native-production.md)

ARCH-001 is the owner-required device provider correction in the same PR. The provider-free core, third provider and exact compatibility checks passed locally. Integration remains subject to review and owner authorization. [Provider contract](../engineering/device-providers.md), [corrected Windows candidate](../verification/windows-device-providers.md)

RT-001 remains partial. This milestone bounds occurrence traversal, shares the production kernel and reuses the schedule for lightweight mixer changes. Keep owner approvals, audible checks, multi-DPI and sustained hardware verification separately tracked in the [backlog](backlog.md).

Next, ASSET-001 and INST-002 establish immutable imports and a sample instrument. PATTERN-002 follows for multi-instrument step patterns.
