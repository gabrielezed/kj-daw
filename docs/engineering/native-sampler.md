# Native Sampler

The application composition root registers `kj.sampler` at provider schema 1. Its controls are generated from the same descriptors consumed by the operation registry. The provider owns its parameters, channel handling, validation, interpolation, pitch mapping and envelope. It depends only on the device contracts.

| Control | Default | Range |
| --- | --- | --- |
| Sample | Unassigned | One admitted mono or stereo audio asset |
| Root MIDI Note | 60 | 0–127 |
| Playback Mode | One-shot | One-shot or Note-gated |
| Output Level | −6 dB | −60 to +12 dB in 0.1 dB editor steps |
| Sample Start | 0‰ | 0–999‰ of source frames |
| Sample End | 1000‰ | 1–1000‰ of source frames, after start |
| Release | 30 ms | 0–2,000 ms, used in Note-gated mode |

Start rounds down and end rounds up to whole source frames. Playback interpolates adjacent frames linearly and holds the last selected frame to the exclusive end. The source position at output frame offset `n` is `n × sourceRate / deviceRate × 2^((pitch − root) / 12)`. Velocity scales the linear amplitude by velocity divided by 127. There is no anti-aliasing low-pass stage, so upward transposition of wideband sounds can alias. Both stereo source channels contribute to the mono instrument output as `(L + R) / 2`. Track pan places that mono result on the stereo production bus. Previewing a source in the asset library also uses a mono average. The stored source retains all original channels.

One-shot playback continues to the selected source end, even after MIDI note-off. Note-gated playback stays at full level while held and decays linearly from note-off, ending at the earlier of the release or the sample end. Each occurrence has independent time, velocity and release. Offsets reconstruct the same playback on seek or excerpt. A note that exceeds the host's 120-second post-note limit at the requested pitch is rejected with a limit error. Local production export and retained analysis enforce their own output and voice-work budgets. [Local export](production-export.md#timing-and-storage) · [Retained analysis](render-analysis.md)

## Desktop workflow

1. Use **File → New**, then click **Assets** in the arrangement toolbar. **Import WAV…** accepts up to 16 files per selection. A blank project keeps imported audio in retained memory until the first save.
2. Select an asset to see its waveform. Search by name and press **Audition** to hear the source. Edit the name field and press Enter to rename. **Remove** is enabled when the asset has no track references.
3. Use **+ MIDI Track**, then **Track → Track Instrument…**. Choose **Sampler** and choose an asset in **Sample**. Press **Audition** to preview MIDI note 60, or use the piano roll to audition other pitches. Repeat for more tracks.
4. Draw a clip in the arrangement and open its piano roll to enter notes. Use **Patterns** and the existing linked duplication and **Make Unique** operations to repeat and vary phrases. Add a Poly Synth track for harmonic or melodic material.
5. Press Play. Open **View → Mixer** to adjust gain, pan, mute and solo and observe track and master meters.
6. Save the project. In a disposable test, move the original WAV files away, reopen the saved project, and audition or play again. Use **File → Save As…** to make a portable copy. Move or copy the resulting project with its matching `.kj-assets` companion directory.
7. Use **File → Export Stereo WAV…** for the production mix. **Export Reference Mono WAV…** is the historical synthesis comparison profile.
8. For unavailable audio, select the affected asset in **Assets** and use **Restore…** with an exact copy of the original WAV. Assigned unavailable tracks play silently, and production rendering reports unavailable dependencies.

Use **File → Open After Hours** to explore the editable [eight-bar fixture](../../tests/fixtures/after-hours/README.md).

## Programmatic workflow

With approved project read and write scopes, use `kj_discover_operations` with `assets: true`, then `kj_query` with `kind: assets` or `kind: resources` at a pinned revision. Use the discovered provider type and binding ID with `devices.assign-instrument` and `devices.bind-audio`. An asset ID of `"0"` clears a binding. Use ordinary source, note, placement, timing, mixer and device commands. Preview edits before committing and use shared undo afterward.

With audio render and analyze scopes, choose `production-stereo` and render a pinned revision or proposed batch. Each render job holds its project snapshot, including verified asset content. Runtime media accounting covers resident media across snapshots and jobs, independently of PCM output reservation. Use the usual per-channel analysis and release the results through the job tool. External file selection and restoration are local operations.
