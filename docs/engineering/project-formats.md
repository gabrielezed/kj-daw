# Project records and migration

The [persistence specification](../specifications/07-persistence-and-assets.md) defines text encoding and validation. Each file contains a header, project record, body and final `end`.

| Format | Records in order |
| --- | --- |
| Format 1 | `KJ-PROJECT 1`, `project NAME MILLI_BPM NEXT_ID`, then `track ID NAME`, its `clip ID NAME START LENGTH` records and each clip's `note ID START DURATION PITCH VELOCITY` records. [Golden file](../../tests/fixtures/evening-study.kj) |
| Format 2 | `KJ-PROJECT 2`, `project NAME MILLI_BPM NEXT_ID NEXT_SOURCE_ID`, then `source ID NAME LENGTH` records with their `note ID START DURATION PITCH VELOCITY` records, then `track ID NAME` and its `clip ID NAME START LENGTH SOURCE_ID` records. [Golden file](../../tests/fixtures/harbor-signals.kj) |
| Format 3 | `KJ-PROJECT 3`, `project NAME NEXT_ID NEXT_SOURCE_ID NEXT_TIMING_ID`, all `tempo ID START MILLI_BPM` records, then all `meter ID START NUMERATOR DENOMINATOR` records, then the format 2 source, note, track and clip body. [Golden file](../../tests/fixtures/lantern-crossing.kj) |
| Format 4 | `KJ-PROJECT 4`, `project NAME NEXT_ID NEXT_SOURCE_ID NEXT_TIMING_ID MASTER_GAIN`, the format 3 timing, source and clip body, and `track ID NAME GAIN PAN MUTE SOLO INSTRUMENT [WAVE LEVEL ATTACK DECAY SUSTAIN RELEASE]`. Poly Synth (1) requires the six ordered parameters. Reference Sine (0) ends at the instrument field. Mute and solo are 0 or 1. [Production fixture](../../tests/fixtures/copper-coast.kj) |
| Format 5 | `KJ-PROJECT 5`, format 4 project, timing, sources and clips, and `track ID NAME GAIN PAN MUTE SOLO "TYPE" SCHEMA PARAMETER_COUNT OPAQUE_BYTES`. Immediately following the track are its `parameter ID VALUE` records in ascending ID order, then its `device-blob LOWERCASE_HEX` records, then its clips. [Golden file](../../tests/fixtures/copper-coast-v5.kj) |
| Format 6 | `KJ-PROJECT 6`, format 5 project metadata followed by the versioned [assets manifest](audio-assets.md). Each track can include ascending `audio-binding NAME ASSET_ID` records after its device state and before its clip records. [Production fixture](../../tests/fixtures/after-hours/after-hours.kj) |

Format 1 becomes the canonical model in memory. For each clip in stored order, migration assigns a fresh typed source ID in a separate namespace and moves that clip's notes to it. Track IDs, placement IDs, note IDs, notes, names, timing, ordering and the original next-ID watermark are preserved. Identical old clips stay independent. The legacy 100,000-entity and ID limits remain readable, even when the legacy allocator is exhausted. Format 2 adds an independent source limit and allocator.

Formats 1 and 2 supply the original tempo as timing ID 1 at tick zero, add timing ID 2 for the initial 4/4 meter, and start the timing allocator at 3. Format 2 preserves the original source IDs and allocator. The decoder validates timing order, identity, point values and meter boundary compatibility before exposing format 3 projects. See the [map contract](timing-maps.md#editing-and-identities).

Formats 1–3 decode to Reference Sine and a unity master and track gain, centered pan, mute off and solo off. Their timing, source and placement identities and reference mono WAV are preserved. [Instrument and mixer values](native-production.md) define the format 4 units and defaults.

Format 5 values use `b:0` or `b:1` for boolean, `i:` followed by a signed decimal integer, or `f:` followed by a finite decimal double. Opaque bytes use 480-byte chunks except the last. IDs, state bounds, available versus missing providers, and schema evolution are defined in the [device contract](device-providers.md). Historical ordinals map to the corresponding stable types at schema 1.

Formats 1–5 decode to an empty audio manifest and binding set. Desktop Save on an older project opens Save As. Use a new destination. `kj-headless migrate INPUT NEW_OUTPUT` validates the input, stages format 6, validates it again, and publishes only to a new destination. `kj-headless apply INPUT BATCH NEW_OUTPUT` also writes the latest format. Existing older project files and unsupported future versions cannot be overwritten by routine current-format publication. Recovery can still complete an interrupted publication from a previous writer version when its original candidate and journal validate.
