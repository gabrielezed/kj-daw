# ASSET-001 and INST-002 Immutable audio assets and native sampler

**Status: VERIFY.** The owner integrated INST-001, MIX-001 and ARCH-001 through [PR #7](https://github.com/gabrielezed/kj-daw/pull/7) at `f592478b16fc32bbb74cb965d487c3a7674cbd73`. The current increment starts at that baseline on `codex/audio-assets-sampler`.

ASSET-001 establishes local PCM WAV import, format 6 and a recoverable SHA-256 companion store. INST-002 consumes typed resource bindings through the established provider host. The editable After Hours fixture exercises sample playback alongside Poly Synth and the stereo mixer. [Asset contract](../engineering/audio-assets.md) · [Sampler walkthrough](../engineering/native-sampler.md) · [Verification](../verification/windows-audio-assets-sampler.md) · [Integration PR #8](https://github.com/gabrielezed/kj-daw/pull/8)

Keep native file selection, owner musical playtest, Codex host consent, device endurance and physical durability evidence separate from deterministic component, process and SDK tests. Remote approval for external file selection remains open.

PATTERN-002 follows this increment with general-purpose registered instrument lanes. [Backlog](backlog.md)
