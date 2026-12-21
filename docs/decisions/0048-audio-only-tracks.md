# ADR-048 | Audio-only tracks through a reserved device type

Status: proposed for UX-003 on 21 December 2026; implemented.

## Context

Every track carries an instrument `DeviceState`. An empty type has always meant "the composition default", so files from format 4 and earlier, and tracks created by `tracks.add`, sound with the Reference Sine. The owner reported that a track meant only for audio shows "Reference Sine" in the mixer and asked for an "Audio Only" choice. There was no state, operation or read that said a track has no instrument.

## Decision

Reserve the device type `kj.audio-only` (schema 1, no parameters, bindings or opaque state) in `device_contracts` as the absence of an instrument. It is not a provider: catalog registration and `admit` reject an instrument or effect with that identity, `resolve` returns no provider, and `device_label` reads "Audio only".

- `devices.remove-instrument track` sets the reserved state in one undoable transaction. `devices.assign-instrument` replaces it with a real instrument as before. The operation is published only in the `discover-routing` profile, so older profiles keep their counts.
- Playback and renders skip the notes of an audio-only track without marking it unavailable. Its audio items, inserts, sends and automation are unchanged. Production render admission and the desktop's unavailable-instrument count ignore it.
- Device parameter edits, resets and provider operations on an audio-only track fail with `missing`, as they do for an unavailable provider.
- The state is stored with the existing device record, so the project format does not change. A build without this ADR opens such a file and shows the track as "Unavailable: kj.audio-only", silent, which is the same sound.
- The desktop composes `tracks.add` (or `tracks.add-child`) with `devices.remove-instrument` when the musician adds, names or imports a track. The instrument selector offers None (audio only). `tracks.add` itself keeps its default instrument for API compatibility.

## Alternatives

A track flag or an optional instrument would need a format migration and would change the meaning of the empty type that older files rely on. A silent native provider would publish a fake instrument in discovery, receive and schedule notes for nothing, and would have to be named by the desktop to become the default, against ARCH-001.

## Consequences

Agents read the reserved type from `routing.list` and `resources.tracks` and can clear or restore an instrument through public operations. Generic code tests the state with `audio_only()` instead of naming a provider. Reconsider if instruments become optional in the model at a future format change; the reserved type then migrates to the new representation.
