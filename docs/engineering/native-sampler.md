# Native Sampler

The application composition root registers `kj.sampler` at provider schema 4 ([ADR-035](../decisions/0035-sampler-editing.md)). Its controls are generated from the same descriptors consumed by the operation registry. The provider owns its parameters, channel handling, validation, interpolation, pitch mapping, loops, slices and envelope. It depends only on the device contracts and the [sample analysis](sample-analysis.md) module.

| Control | Default | Range |
| --- | --- | --- |
| Sample | Unassigned | One admitted mono or stereo audio asset |
| Sample Start | 0 % | 0–100 % of source frames, before Sample End. Marker over the waveform |
| Sample End | 100 % | 0–100 % of source frames. Marker over the waveform |
| Fade In / Fade Out | 0 ms | 0–1,000 ms of source time at the cut points (or slice edges) |
| Reverse | Off | Plays the selected region backwards |
| Root Note | 60 (C4) | 0–127. The key that plays at the original pitch, and the first slice key |
| Transpose | 0 st | −48 to +48 semitones |
| Fine Tune | 0 ct | −100 to +100 cents |
| Follow Keyboard | On | Off plays every key at the root pitch plus transpose |
| Playback Mode | One-shot | One-shot, Note-gated or Sustain loop |
| Loop Start / Loop End | 0 % / 100 % | 0–100 % of source frames, start before end. Markers over the waveform |
| Loop Crossfade | 0 ms | 0–1,000 ms of source time |
| Attack / Decay | 0 ms | 0–10,000 ms |
| Sustain | 100 % | 0–100 % |
| Release | 30 ms | 0–10,000 ms, after note-off in Note-gated and Sustain loop |
| Output Level | −6 dB | −60 to +12 dB |
| Velocity Sensitivity | 100 % | 0 % ignores velocity, 100 % scales level by velocity/127 |
| Slices | 1 | 1–64 slices of the selected region, equal by default |
| Interpolation | Cubic | Linear or Cubic. Schema 1 projects migrate to Linear |
| Stereo | On | Off sums a two-channel sample to mono. Projects saved with schemas 1 to 3 migrate to Off |

Positions are percentages of the source frames; a value within a millionth of a frame of a whole frame snaps to it, so any frame is reachable. Start rounds down and end rounds up to whole frames. The loop is clipped to the selected region, and an empty intersection loops the whole region. Reverse also mirrors the loop.

The playback rate is `sourceRate / deviceRate × 2^(semitones / 12)` with `semitones = transpose + fine / 100`, plus `pitch − root` when Follow Keyboard is on. Linear interpolation blends adjacent frames; cubic uses a Catmull-Rom spline over four frames, which passes through every source frame. Both hold the last selected frame to the exclusive end. There is no anti-aliasing low-pass stage, so upward transposition of wideband sounds can alias. With Stereo on, a two-channel sample plays each channel on its own side at unity gain, and track pan works as a balance control, as for audio items and plug-ins. With Stereo off, both channels are summed as `(L + R) / 2` and track pan places that mono result with constant power (-3 dB at centre), so switching changes the level. Mono samples always use the constant-power path. The reference mono export always hears the sum.

A pitch bend adds `bend / 8192 × Bend Range` semitones, and an automation lane on transpose, fine tune or gain moves the sound while the note plays. MIDI volume (CC 7) and expression (CC 11) scale the level and the sustain pedal (CC 64) holds released notes. Every other parameter is read when a note starts ([ADR-058](../decisions/0058-instrument-automation-and-midi-controls.md)).

One-shot playback continues to the selected end, even after note-off, and ignores the release. Note-gated stops at the earlier of the selected end or note-off plus release. Sustain loop plays to the loop end, then repeats the loop while the key is held and through the release. Loop Crossfade blends the end of the loop with the material just before the loop start, so it is limited by the distance from the region start to the loop start. The amplitude envelope is linear attack, decay to sustain, and a linear release from the level at note-off. A note whose sustain is 0 ends after attack and decay. Velocity scales the linear amplitude by `1 − s + s × velocity / 127`, where `s` is the sensitivity.

With Slices above 1 and both custom markers and Slice by Velocity off, the selected region is divided into equal slices in source order. The root key plays slice 1, the next key slice 2 and so on; other keys are silent. Slices play at the root pitch plus transpose and fine tune, loop the whole slice in Sustain loop, and take the fades at their own edges.

Each occurrence has independent time, velocity and release. Offsets reconstruct the same playback on seek or excerpt. A note that exceeds the host's 120-second post-note limit at the requested pitch is rejected with a limit error. Local production export and retained analysis enforce their own output and voice-work budgets. [Local export](production-export.md#timing-and-storage) · [Retained analysis](render-analysis.md)

Schema 1 states (start and end in permille, linear interpolation) migrate on load and render the same frames. Schemas 2 and 3 migrate with Stereo off. Saving after an edit writes schema 4. The fixtures in `tests/fixtures` remain schema 1 and cover that migration.

Not available yet, because prepared notes carry no state between notes or blocks: filter, choke groups, voice limits and pitch bend. See [ADR-035](../decisions/0035-sampler-editing.md).

## Desktop workflow

1. Use **File → New**, then click **Assets** in the arrangement toolbar. **Import WAV…** accepts up to 16 files per selection. A blank project keeps imported audio in retained memory until the first save.
2. Select an asset to see its waveform. Search by name and press **Audition** to hear the source. Edit the name field and press Enter to rename. **Remove** is enabled when the asset has no track references.
3. Use **+ MIDI Track**, then **Track → Track Instrument…**. Choose **Sampler** and choose an asset in **Sample**. The large waveform shows the played part bright and the rest dimmed, the loop in red, and a marker for Sample Start, Sample End, Loop Start and Loop End: drag a marker to cut the sample or set the loop. Use the wheel to zoom around the pointer, Shift+wheel to scroll and double-click to show the whole sample. The **Analysis** panel finds notes, keys and tempo and [proposes cuts](sample-analysis.md#using-it-in-the-sampler). Below it, the Sample, Pitch, Playback, Envelope and Output panels hold knobs and LED switches: drag a knob up or down, hold Ctrl for fine moves, double-click to reset, or click its value to type one. Press **Audition** to preview MIDI note 60, or use the piano roll to audition other pitches. Repeat for more tracks.
4. Draw a clip in the arrangement and open its piano roll to enter notes. Use **Patterns** and the existing linked duplication and **Make Unique** operations to repeat and vary phrases. Add a Poly Synth track for harmonic or melodic material.
5. Press Play. Open **View → Mixer** to adjust gain, pan, mute and solo and observe track and master meters.
6. Save the project. In a disposable test, move the original WAV files away, reopen the saved project, and audition or play again. Use **File → Save As…** to make a portable copy. Move or copy the resulting project with its matching `.kj-assets` companion directory.
7. Use **File → Render…** for the production mix. **Export Reference Mono WAV…** is the historical synthesis comparison profile.
8. For unavailable audio, select the affected asset in **Assets** and use **Restore…** with an exact copy of the original WAV. Assigned unavailable tracks play silently, and production rendering reports unavailable dependencies.

To explore a finished project, open a copy of the [eight-bar test fixture](../../tests/fixtures/after-hours/README.md) together with its asset directory.

## Programmatic workflow

With approved project read and write scopes, use `kj_discover_operations` with `device: "kj.sampler"` and `detail: "full"`, then `kj_query` with `kind: assets` or `kind: resources` at a pinned revision. Use the discovered provider type and binding ID with `devices.assign-instrument` and `devices.bind-audio`, and `devices.set-parameter` for each control. Parameters whose discovery row carries `"binding": "sample"` are positions in percent of the bound sample's frames; use the asset's `frames` from `kind: assets` to convert a frame to a percentage. An asset ID of `"0"` clears a binding. To set the root from the sample itself, send `devices.invoke TRACK "match-root" "none"`; `kj_query` kind `device_operation` with `operation: detect-root` (or `kj-headless device-query PROJECT TRACK detect-root none`) reports the estimate without changing the project; it needs `audio.analyze`. When strict detection fails on a thick detuned sound, `detect-root` returns the best candidate with low confidence and `uncertain: true` (noise and silence still fail), and `match-root` refuses uncertain estimates unless `allow-uncertain=i:1` is passed. To check which written notes on a track sound outside a key (accounting for sample pitch, root, transpose and fine tuning), query `notes_outside_key` (`kj_query` kind `notes_outside_key` or `kj-headless query PROJECT notes_outside_key track=TRACK key=A scale=minor`); sliced states report `mapped: false` with a reason instead of guessing. `kj_analyze_asset` reads the [notes, keys, phrases and tempo](sample-analysis.md) of the asset. Use ordinary source, note, placement, timing, mixer and device commands. Preview edits before committing and use shared undo afterward.

With audio render and analyze scopes, choose `production-stereo` and render a pinned revision or proposed batch. Each render job holds its project snapshot, including verified asset content. Runtime media accounting covers resident media across snapshots and jobs, independently of PCM output reservation. Use the usual per-channel analysis and release the results through the job tool. External file selection and restoration are local operations.

To start from an audio item, use **New Instrument from Item** in its menu, or `tracks.add-from-item` with type `kj.sampler`. The new track plays exactly the selected frames of the same recording, with the item's gain, pitch, direction and fades. The root is the detected note, or stays C4 when there is no stable pitch. With `slices` 1, or **One Key per Hit**, each detected hit gets its own key. The Sampler does not stretch, and says so in `leftOut` ([ADR-098](../decisions/0098-instruments-from-audio-items.md)).

## Programmatic coverage

Every Sampler control above, and its audio binding, is reachable through generic discovery, `devices.*` transactions, the `devices` and `resources` queries, candidate and committed render, persistence and shared history. No sampler-specific code exists in the registry, live gateway or MCP adapter. A frame-exact window uses `100 × frame / frames`; the provider snaps it to that frame for any source length. Interdependent bounds go in one batch in any order; the provider checks the final state (DEVICE-002). Every parameter publishes a description; loop bounds and crossfade publish that they act only in Sustain loop with one slice, release only in note-gated and Sustain loop, fade-out only without a loop and key tracking only with one slice; start and end, and the loop bounds, publish their ordering ([ADR-039](../decisions/0039-device-parameter-semantics.md)). Instrument parameters cannot be automated yet (AUTO-001), which discovery states. Root-note detection is two declared operations ([ADR-036](../decisions/0036-provider-semantic-operations.md)): the query `detect-root` estimates the played region's pitch (strict YIN over up to eight windows, falling back to an uncertain averaged-correlation candidate with low confidence and `uncertain: true` on thick detuned sounds; noise and silence fail) and the mutation `match-root` sets `root` and `fine` from it in one undoable edit (refusing uncertain estimates unless `allow-uncertain=i:1`). The optional `InstrumentProvider::pitch_mapping` contract lets the generic `notes_outside_key` query (`tracks.notes-outside-key`) list written notes whose heard pitch falls outside a chosen key and scale. Filters and choke groups do not exist yet; when they do, they follow the [programmability contract](device-providers.md#programmability-contract) and, where they are more than parameters, [ADR-036](../decisions/0036-provider-semantic-operations.md).

Verification: `[coverage]` in `tests/unit/coverage.cpp` builds a complete configuration of every parameter through the text API, checks rejected values and cross-field violations, preview and commit equality, candidate and committed render, the public state read, save and reopen with identical state and audio, undo and redo, and exact frame windows for arbitrary lengths. `tests/mcp/assets_workflow.py` repeats the configuration, validation, candidate render, commit, undo and redo through an independent MCP client, with a desktop save and reopen in between.

## Slice mapping

With multiple slices and `velocity-slices` enabled, MIDI velocities 1–127 select consecutive slices by floor((velocity − 1) × slices / 127). Each semitone from Root transposes that slice. Set Velocity Sensitivity to zero for constant gain. Schemas 1 and 2 default to key selection.

Use `devices.invoke` with `set-marker` and `index=i:1,position=f:35` to move the first interior boundary to 35% of the played region in source order. Query `slice-marker` with `index=i:1` for its position and custom flag. Read indices 1 through Slices minus one. Invoke `clear-markers` with `none` before changing the count. This restores equal division, as does `devices.reset-parameters`. Positions follow the selected region when trimmed. Very short intervals can round to zero frames and play silence.

`detect-slices` replaces markers and count on a region up to 120 seconds long. It starts a slice at most 5 ms before each drum hit or other attack, found from rises in 24 frequency bands. `sensitivity` (0 to 100 %, default 50) says how little a hit may stand out, and `threshold` leaves out hits below a linear peak. With more than 63 hits the strongest win: the `count-attacks` query, with the same arguments, returns `attacks`, `slices` and `limited`. Preview and adjust boundaries before committing. A region without distinct internal attacks is rejected. `slice-phrases`, `add-marker`, `remove-marker` and `join-slices` cut at pauses and by hand, and `match-key` transposes to a key ([reference](sample-analysis.md#using-it-in-the-sampler)).
