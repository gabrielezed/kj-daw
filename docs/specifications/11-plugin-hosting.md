# Plugin hosting

[ADR-016](../decisions/0016-device-provider-boundaries.md) establishes the static provider contract for native instruments and a generic persisted slot for unavailable devices. External plugin scanning, stateful track processing, third-party lifecycle and ABI boundaries remain separate from this native contract.

**Proposed contract for REQ-07.** Target VST3 and CLAP on relevant platforms and AU on macOS, with a tested compatibility matrix before advertising support. Scan out-of-process with time and memory limits. Identify plugins by format-defined ID, provider and canonical fingerprint; treat installation paths as platform hints. Validate layouts, bus activation and event support before the processing plan is published.

Instantiate, prepare, stop and release on documented owning threads. Map parameter IDs to ranges, display units, enumeration and automation metadata when exposed by the vendor. Store opaque state blobs with provenance and support a placeholder that preserves state, ports and routing when a plugin is unavailable. Presets and native editor attachment each follow format lifecycle rules. Derive reported delay into graph alignment and respond to updates outside the callback. Crashes should produce actionable diagnostics and preserve project recoverability.

Compare in-process playback and process isolation with deadline and IPC measurements. Accept bounded scan failure, save/reopen with a real plugin, channel and sidechain fixtures, missing restoration and automation fidelity. Plugin-specific internal state is available only through supported interfaces.
