# PLUGIN-001 First VST3 instrument hosting

**PARTIAL.** [Draft PR #11](https://github.com/gabrielezed/kj-daw/pull/11) continues from main at 6ec7e37f055602f7d40654243c98156260f6d6f2. Project format 7 and API 1 remain in use.

Windows x64 now has isolated discovery, per-session admission, an original instrument editor independent of MIDI events and actual VST3 playback and production stereo export. See [musician workflow](../engineering/vst3-instruments.md), [ADR-023](../decisions/0023-vst3-instrument-admission.md) and [verification](../verification/windows-vst3-instruments.md). Continue with vendor gestures and presets during playback, broader state and scanner failures, and physical audio measurements.

RT-001 remains PARTIAL for cross-endpoint coverage, audible transitions, endurance and underruns. [Generic admission evidence](../verification/windows-processor-lifecycle.md) remains valid for the earlier foundation. [Backlog](backlog.md) · [Deferred owner review](../verification/owner-acceptance.md)
