# Project object model

**Baseline contract for REQ-02.** A project owns MIDI sources and ordered MIDI tracks. Tracks own ordered placements (called clips in the existing API). A placement references exactly one source. A source owns its source-relative notes and can outlive every placement. A source and a placement have independent names. The [pattern contract](../engineering/midi-patterns.md) specifies full-source placement, linking, copying, detachment and lifetime.

Tracks, placements, notes and markers ([ADR-052](../decisions/0052-named-sections.md)) share the original document ID namespace and allocator. Sources have a typed namespace and a separate monotonic allocator. Tempo and meter point IDs are typed and share one additional allocator. IDs are positive integers through 2^53−1. The source library persists in ascending source ID order. Undo retains all three watermarks and provisional or failed edits consume none. Independently edited files can allocate overlapping identities. This format gives no cross-file or shared-ancestry identity semantics.

The model accepts at most 100,000 tracks, placements and notes combined, and at most 100,000 MIDI sources. Names are 1–160 UTF-8 bytes without C0/C1 controls or ASCII-only whitespace. Positive source, placement and note ranges are bounded by musical time. Notes fit inside the source. MIDI pitch is 0–127 and note-on velocity 1–127. Overlaps are legal. Loaded and candidate models are validated before publication.

The [timing maps](../engineering/timing-maps.md) belong to the project, in ascending tick order with required initial points. They do not own source or placement timing.

A project also owns reusable multi-instrument patterns and whole-pattern arrangement placements. Each ordered lane binds one compatible-length MIDI source to a track. The original shared entity allocator includes pattern, lane and pattern placement IDs. The source remains the owner of notes and uses its existing allocator. See [multi-instrument patterns](../engineering/channel-rack.md).

Each track owns one instrument slot and persistent gain, pan and mute, and a Solo switch that is saved but is listening state ([ADR-073](../decisions/0073-solo-is-for-listening.md)). The project owns master gain. The slot stores a qualified type ID, provider schema and bounded typed or opaque state. The track ID addresses the slot independently of sources and placements. Missing providers remain representable. Meters and audition are runtime state. [Provider contract](../engineering/device-providers.md) · [Mixer contract](../engineering/native-production.md)

**Proposed extensions.** Markers and regions reference the project timeline. Audio placements reference immutable assets and source offsets. Devices, instruments, plugins and presets belong to tracks or buses. Parameters own stable plugin-scoped identities and unit metadata. Automation and modulation target parameters by ID. Routing connects typed ports. Persistent scripts store source, bindings, parameters and generated-object provenance. Version metadata lives in the revision store. Runtime device state, transport position, selection and UI layout have separate lifecycles.

Acceptance requires duplicate-ID and dangling-reference rejection, stable identity under reorder and migration, and explicit cascade or rejection for every new dependent relationship. Project-scoped identity encoding across branches is open.

[Format 8](../engineering/project-formats.md) adds stable stereo groups, two distinct track destinations and owned insert slots. See [ADR-024](../decisions/0024-serial-routing.md) for allocator, deletion and topology rules.

A track may own instrument material and one complete audio asset starting at a project tick. Up to 64 tracks may hold audio. Parent IDs describe contiguous preorder with at most eight levels. Removing a parent with children fails. The output of a track is the master, a group or its own parent, which then processes it ([ADR-025](../decisions/0025-track-lanes.md), [ADR-091](../decisions/0091-a-parent-track-carries-its-children.md)).
