# ADR-017 Immutable project audio assets

Status: implemented for the local asset storage checkpoint. See [the operating contract](../engineering/audio-assets.md).

Use manifest version 1 inside project format 6. Asset IDs have their own monotonic allocator. A SHA-256 digest addresses one exact original byte stream within the portable project companion directory. Logical renaming and deletion affect the manifest. Copying a project preserves logical IDs and publishes its required objects into the destination.

Use retained verified media handles for unsaved and admitted content. The local decoder owns validation and allocation, while the project owns structural identity and lifetime through snapshots. A musical command receives a verified handle after local file selection. The operations exposed to general project writers cannot create one from a path.

Publish verified objects under the project writer lock before preparing the recoverable document. A crash may leave an unreferenced object or a disposable staged object. A ready manifest is eligible for recovery only when its new objects still verify. Avoid automatic object collection while history, playback or render references may exist.

An embedded container would couple every document publication to media size. Persistent external references would depend on the original location. The companion directory preserves independent plain-text recovery and explicit portable ownership.
