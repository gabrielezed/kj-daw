# Plugin hosting

[ADR-016](../decisions/0016-device-provider-boundaries.md) establishes the static provider contract for native instruments and a generic persisted slot for unavailable devices. External plugin scanning, stateful track processing, third-party lifecycle and ABI boundaries remain separate from this native contract.

**Proposed contract for REQ-07.** Target VST3 and CLAP on relevant platforms and AU on macOS, with a tested compatibility matrix before advertising support. Scan out-of-process with time and memory limits. Identify plugins by format-defined ID, provider and canonical fingerprint; treat installation paths as platform hints. Validate layouts, bus activation and event support before the processing plan is published.

Instantiate, prepare, stop and release on documented owning threads. Map parameter IDs to ranges, display units, enumeration and automation metadata when exposed by the vendor. Store opaque state blobs with provenance and support a placeholder that preserves state, ports and routing when a plugin is unavailable. Presets and native editor attachment each follow format lifecycle rules. Derive reported delay into graph alignment and respond to updates outside the callback. Crashes should produce actionable diagnostics and preserve project recoverability.

Compare in-process playback and process isolation with deadline and IPC measurements. Accept bounded scan failure, save/reopen with a real plugin, channel and sidechain fixtures, missing restoration and automation fidelity. Plugin-specific internal state is available only through supported interfaces.

## Retained processor prerequisites for PLUGIN-001

Specify and verify a generic retained processor lifecycle before connecting a VST3 adapter. Control or worker threads construct, restore opaque state, negotiate ports, prepare and publish. Live and offline contexts own independent instances. Sequential processing delivers ordered MIDI events at exact block-relative offsets and retains mutable DSP state between blocks. Define deterministic note ordering, reset and seek behavior, including the preroll or state reconstruction necessary for an excerpt. Define tail and latency reporting, latency compensation, handling of state restoration and processing failures, and explicit release and retirement after the final callback or offline block. RT-001 must verify bounded publication and retirement off the callback, deadline behavior during edits and separate offline execution before external instances enter the graph.

Bring the first adapter and a real instrument through isolated scanning, playback, state and parameter restore, native editor lifecycle and production export after the generic lifecycle passes. The export sink accepts sequential PCM from a processing context and needs no plugin format knowledge. [ADR-020](../decisions/0020-streamed-production-export.md)

[ADR-022](../decisions/0022-processor-lifecycle.md) and [thread-affine verification](../verification/windows-processor-lifecycle.md) pass generic admission for cooperative in-process instruments. PLUGIN-001 is READY for implementation. Validate a real plugin against these limits, including bounded owner work, cancellation, module lifetime, editor teardown and crash recovery. No external code is enabled by this result.
