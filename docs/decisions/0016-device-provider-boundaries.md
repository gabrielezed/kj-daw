# ADR-016 Explicit instrument providers

Status: accepted for ARCH-001. Supersedes the concrete slot state and synthesis ownership in [ADR-015](0015-native-track-processing.md). ADR-015 remains the record of the original production increment and its signal and mixing decisions.

The canonical track slot stores a stable qualified device type, provider schema and bounded typed state. The application assembles an immutable catalog from independently linked native targets. Commands resolve device and parameter metadata through the catalog. Generic persistence encodes the slot structurally, and the editor generates controls from the catalog. The host schedules note occurrences and invokes prepared block processors. Each provider owns its descriptors, default configuration, semantic validation and DSP.

Use format 5 for generic device state. Keep format 4 and its numeric operation aliases in narrow versioned readers and adapters. Historical mono export explicitly uses the selected compatibility renderer. Missing devices retain their saved state, run as silent tracks in playback and block a production render that requires them. This preserves project editability and distinguishes a missing asset or implementation from a valid complete mix.

Native providers are statically composed and trusted. This decision introduces no dynamic library loading or external plugin ABI. The first contract is a bounded MIDI note-occurrence path with absolute frame reconstruction and optional immutable prepared resources. A future processor requiring retained track-level mutable state needs a separate, justified processing lifecycle. See the [provider contract](../engineering/device-providers.md).
