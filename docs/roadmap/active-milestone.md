# EXPORT-001 Long-form production export

**Status VERIFY.** [Draft PR #10](https://github.com/gabrielezed/kj-daw/pull/10) tracks `codex/long-form-export`, based on PATTERN-002 integrated in [PR #9](https://github.com/gabrielezed/kj-daw/pull/9) at `78ca1eab2a3154c0f15a13a384974bf8400bc9bb`. It keeps project format 7 and existing operation discovery.

The production workflow covers long playback and desktop and headless stereo PCM16 publication. See [ADR-020](../decisions/0020-streamed-production-export.md), the [local contract](../engineering/production-export.md), [Windows evidence](../verification/windows-production-export.md) and [deferred owner checks](../verification/owner-acceptance.md).

Next, verify the retained processor lifecycle and relevant RT-001 publication and retirement gates before connecting the first VST3 instrument. [Backlog](backlog.md)
