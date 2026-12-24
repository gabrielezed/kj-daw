# ADR-080 | Preset files that other hosts read

Status: proposed, implemented for [#111](https://github.com/gabrielezed/kj-daw/issues/111), PRESET-001.

**Context.** [ADR-079](0079-device-presets.md) gave every device presets in a library of the user. Sounds also arrive as `.vstpreset` files, and a KJ preset could not leave KJ. A client must not read or write files by itself ([security model](../specifications/16-security-model.md)).

**Decision.**

- **A file goes through the library.** Import adds a preset to the library, export writes one from it. The project never changes: applying stays an ordinary edit.
- **The provider owns the format.** `DevicePresetFiles` in the provider contract names the extension and the size limit, checks the first bytes, reads and writes. Generic code knows no format. A device without it has no import or export. The VST3 host offers `.vstpreset`, whose bytes are what a KJ state already holds after the digest.
- **The plug-in decides.** An import is restored once in an isolated child before the library changes. An export with explicit values lets the plug-in take them and save itself, so the file sounds the same elsewhere. Without explicit values the stored bytes are written as they are. One such job runs at a time, on a worker thread.
- **The musician confirms every file.** `presets.import` takes a device type, an absolute path and a name. KJ pins the file and checks its path, extension, size and class before it asks, as in [ADR-046](0046-authorized-audio-asset-import.md). `presets.export` proposes a file name only and follows [ADR-051](0051-agent-save-and-export.md) for folder, collisions and native dialog. Both use the `presets.manage` scope and `files.status`. [Allow All](0069-allow-all-in-this-session.md) waives the question.

**Alternatives.** Import straight into a slot would need a second way to apply a state. A separate scope would add nothing, because each file is confirmed. Converting bytes without the plug-in would accept content that fails later.

**Consequences.** The device must be loaded, and an answer can take some seconds. Files over 256 KiB are refused with `limit`, like every device state. Vendor formats such as `.fxp` or private libraries stay out. The headless CLI hosts no plug-ins, so it has no import or export.

**Reconsider** the size limit together with ADR-079.

**Evidence.** `tests/unit/presets.cpp`, `tests/vst3/verification.cpp` and `tests/mcp/vst3_workflow.py`. Files of commercial plug-ins remain an owner check.
