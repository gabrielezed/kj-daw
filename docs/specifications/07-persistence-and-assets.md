# Persistence and assets

**Contract for REQ-04.** KJ reads UTF-8 line-oriented formats 1–16 and writes format 16. Files begin with `KJ-PROJECT VERSION`, use decimal integers and quoted strings with backslash escaping, and end with `end`. Records are bounded at 1,024 bytes. Readers accept LF, CRLF and an EOF-terminated final record. Writers use LF without BOM. Unknown file versions, malformed records and invalid object graphs fail before use. Structurally valid device state remains readable when its provider is unavailable.

Project publication follows the [recovery state machine](../engineering/project-recovery.md). It requires exclusive writer ownership, a checked on-disk base and a flushed, re-read candidate before same-volume publication. Recovery uses persisted content identity and explicit owner choices when the published file and candidate coexist. Read-only clients can read the published snapshot. CLI apply requires a separate destination and refuses to replace a project it cannot validate.

Unsaved work is protected by [recovery copies](../decisions/0081-autosave.md) outside the project. They never replace a project file, and only the musician decides what happens to them.

**Format evolution.** Historical decoders map to the validated canonical model. [Project format and migration](../engineering/project-formats.md) defines the representations, allocator compatibility and the safe desktop and headless routes.

**Assets.** Keep verified immutable originals keyed by SHA-256 with a separately versioned manifest describing logical names and source metadata. Publish objects before the referencing document and retain manifest metadata when an object is unavailable. See the [portable storage and import contract](../engineering/audio-assets.md).

Local WAV publication uses a separate staged, validated native replacement and requires explicit overwrite consent. The [export contract](../engineering/production-export.md#destination-and-cancellation) specifies destination protection, cancellation and staging leftovers after process termination.

Format 9 stores optional parent and audio references on each track. Validate the hierarchy and asset reference before publication. See [ADR-025](../decisions/0025-track-lanes.md).

Desktop non-WAV imports persist the decoded signal as a float WAV. Preserve the companion store for exact restoration. [Managed bytes and memory](../engineering/audio-assets.md) follow [ADR-026](../decisions/0026-desktop-audio-import.md).
