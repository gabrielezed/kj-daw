# PATTERN-002 Multi-instrument patterns and Channel Rack

**Status: VERIFY.** The active branch is codex/channel-rack and the candidate is in [draft PR #9](https://github.com/gabrielezed/kj-daw/pull/9). It starts at integrated main 7cb153cb340bbafcd8d89de4bb65d2b3877ed04f, the merge of [PR #8](https://github.com/gabrielezed/kj-daw/pull/8) for ASSET-001 and INST-002.

The production workflow covers arbitrary registered instrument tracks, whole-pattern arrangement, stereo mix and export. Format 7 and equal-length lane source relationships are specified in [ADR-019](../decisions/0019-multi-instrument-patterns.md). [Windows evidence](../verification/windows-channel-rack.md) separates deterministic desktop and SDK checks, native input, runtime probes and owner acceptance.

Use the [blank-project walkthrough](../engineering/channel-rack.md#desktop-walkthrough) and the [Yard Signal fixture](../../tests/fixtures/yard-signal/README.md). Owner listening and native accessibility remain open. Track long-form export in EXPORT-001 and optional musical guidance in MUSIC-INTELLIGENCE. [Backlog](backlog.md)
