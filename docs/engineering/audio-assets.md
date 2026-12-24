# Immutable audio assets

Project format 6 adds `assets 1 NEXT_ASSET_ID COUNT` after the project header record, followed by `audio-asset ID "NAME" SHA256 MEDIA_TYPE BYTES RATE CHANNELS FRAMES`. Duration is the exact ratio of frames to sample rate. Formats 1–5 decode to an empty manifest and migrate by writing a copy. Source paths and availability are runtime facts. The original source path is used only for the selected import.

For `Production.kj`, copy or move the file and its sibling directory `Production.kj.kj-assets` together after resolving interrupted publication. Preserve the correspondence between the names if renaming the project. A portable copy requires the referenced digest objects. The sibling `.kj-recovery` directory is required to recover a pending save at its original path. Save As and copy-based migration verify and publish required assets at the destination. A same-project save can preserve a previously saved unavailable object. Restoring requires bytes with the original digest and metadata. No automatic collection removes committed objects. A companion directory can accumulate unreferenced media across saves. Save As to a fresh destination copies just the selected manifest's objects.

The local decoder accepts little-endian RIFF/WAVE PCM with 8-, 16-, 24- or 32-bit integer samples, mono or stereo, 8–192 kHz. Extensible PCM requires full-width samples and the corresponding mono or stereo layout. Exact file length, padded chunk sizes, sample alignment, rate and frame arithmetic are validated before decoded allocation. Native WAV also supports 32-bit IEEE float, including extensible float. Reject nonfinite samples and magnitudes over 64. WAV storage retains original bytes. The desktop additionally imports MP3, FLAC, Ogg Vorbis and AIFF into portable 32-bit float WAV. It preserves the decoded channel count and sample rate. Source tags and compressed bytes are not archived. Keep the original and the companion directory. MP3 may include encoder delay and padding. See [ADR-026](../decisions/0026-desktop-audio-import.md).

No independent duration cutoff applies to imports. The input file and decoded buffer must each fit 2 GiB. Up to 1,024 logical entries share decoded and encoded backing keyed by digest. The process caps combined retained backing at 2 GiB. Additional transient memory is needed for input, conversion and verification. A converted stereo file at 48 kHz takes about 44 MiB per minute for the managed WAV and decoded samples together. Local imports have no pending queue at the decoder boundary and receive a conflict while a decode is active. The manifest query returns at most 100 entries per page. Undo, redo, previews and offline snapshots retain their own shared references. An unavailable object retains all project metadata.

Durable publication follows [project recovery](project-recovery.md). The writer stages each object under its recovery directory, verifies and flushes it, publishes it by same-volume move, then verifies it at the destination. Only then can it stage the new document. Abandoned object staging is removed by the next writer. An unreferenced completed object is retained. The process-interruption suite covers interruption on both sides of object publication and missing content during candidate recovery. Physical power-loss durability remains a distinct gate.

Local CLI workflow:

```powershell
kj-headless new Production.kj "Production"
kj-headless import-audio Production.kj "C:\Samples\Hit.wav" "Hit"
kj-headless list-assets Production.kj
kj-headless item-levels Production.kj
kj-headless migrate Production.kj Copy.kj
kj-headless restore-audio Production.kj 1 "C:\Backup\Hit.wav"
```

Asset rows include `levels`: the peak and RMS of the whole asset and of each channel, linear with 1.0 at full scale, or `null` when the audio is unavailable. `item-levels` reports the same for each audio item's active source range, with the `normalizeTakeGain` that Normalize Items would set (API-009). Batch edits can rename or remove manifest entries through `assets.rename` and `assets.remove`. `tempo` is the tempo a musician confirmed for the recording, or `null`: `milliBpm`, `firstBeatFrame` (the start of bar 1, in asset frames) and `beatsPerBar`. `assets.set-tempo` and `assets.clear-tempo` write it ([ADR-063](../decisions/0063-confirmed-tempo-and-fit-advice.md)). The current headless discovery profile is `discover-assets`. File import and restore are authorized by explicit local CLI input. See [ADR-017](../decisions/0017-immutable-audio-assets.md).
