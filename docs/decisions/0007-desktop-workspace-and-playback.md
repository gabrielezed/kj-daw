# ADR-007 JUCE desktop slice and playback boundary

**Status.** Implemented for the MIDI workspace slice.

**Decision.** Pin JUCE 8.0.13 by archive digest and gate the desktop target behind `KJ_BUILD_DESKTOP`. Use documented MSVC support on Windows after verified rejection by JUCE on MinGW; keep MinGW for headless builds. Link GUI basics and audio devices with only their transitive modules. Use shared C++ command variants for desktop edits and keep the wire-format additions backward-compatible. Layout preferences and selection belong to the desktop workspace.

For first playback, compile revision-bound sample ranges on the control thread and synthesize the current interval from the immutable plan. Alternatives included pre-rendering a full buffer and building a complete graph immediately. The selected path supports live edits and seeking with a bounded, replaceable reference instrument. It avoids embedding Session ownership in the device domain.

**Consequences.** Desktop output can run before plugin hosting or a durable graph. Playback plan limits, late display-latency correction and the absence of arbitrary device graph routing are explicit. Revisit voice processing, plan preparation and accessibility under profiler and musician evidence. See [desktop architecture](../engineering/desktop-architecture.md) and [verification](../verification/windows-desktop.md).
