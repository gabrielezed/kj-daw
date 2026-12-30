# ADR-075 Render a channel into its own project

Status: proposed, implemented (issue [#152](https://github.com/gabrielezed/kj-daw/issues/152), RENDER-001).

## Context

Resampling is an ordinary step in many styles: play a part, turn it into audio, then cut, reverse or load it in the Sampler. In KJ that meant exporting a WAV with everything else muted, importing it again, placing it by hand and undoing the mutes. An agent also had to ask the musician twice, once to write a file and once to read it back.

## Decision

**Render to Audio** renders one track, one group or the master into a new audio asset of the same project. By default a new audio-only track plays it right after the original, where it was rendered. No file leaves the project and no dialog asks for one.

**A host job with one edit at the end.** A render can take minutes and must be cancellable, so it is not a registry command, which runs inside a transaction. The render reads an immutable revision on a worker. When it ends, the host commits one batch: the asset, the track, its audio item, its routing and the mute. One Undo takes all of it back. Until that commit, Cancel leaves nothing behind.

**The audio comes from the starting revision, the edit goes to the current one.** The musician can go on editing. If the source channel was removed meanwhile, or the tempo map changed and the audio would be placed on a new track, the job fails with a conflict and changes nothing. Other edits do not stop it. If another project was opened, the render is dropped.

**What is captured.** After effects, volume and pan by default, or before the effects: the instrument and the audio items of a track, or the sum that arrives at a group or the master. These are the capture points that stem export uses ([#149](https://github.com/gabrielezed/kj-daw/issues/149)). The source is heard alone. Solo anywhere and the mute of the source itself do not count. A sidechain key still sounds in the effect it drives, but not in the result. Group and master effects are not part of a track's audio, because the new track goes through the same group and master.

**Range.** Everything the source plays, a time range, a named section, or chosen clips and audio items of one track, heard alone. The tail is kept by default and follows the rules of [ADR-070](0070-audible-effect-tails.md). Material after the range never sounds in the tail. The result is cut at the last audible sample plus a short hold.

**Format.** 32-bit float WAV, so nothing clips. One channel when both sides are identical. A silent result is refused, since it would only add an empty asset.

**Limits.** The result joins the recordings of the project in the memory budget of [ADR-090](0090-one-copy-of-each-recording.md), where a quarter is always there for it ([ADR-130](0130-playback-from-the-disk.md)), and must fit in one WAV file. A render that would not fit is refused before it starts, with the length that would.

**The original.** It is kept, or silenced in the same undo step. A track is muted as a whole, even when only some of its clips were rendered. A group has no mute, so its fader goes to silence. Effects keyed by the original after its fader then follow the new track. The master cannot be silenced by its own render.

**Permissions.** Live clients need `audio.render` and `project.write`, and no confirmation. Unlike an import or an export, the job reads and writes no file outside the project, and its edit can be undone like any other.

| Surface | Entry |
| --- | --- |
| Desktop | Track > Render to Audio, and the menus of tracks, clips and audio items |
| CLI | `kj-headless render-to-audio`, native devices only |
| Live session | `bounce.submit`, `bounce.list`, `bounce.status`, `bounce.cancel` |
| MCP | `kj_render_to_audio`, then `kj_audio_job` with kind `bounce` |

## Alternatives

- **An operation in the registry, as `audio-regions.glue`.** It would hold the session during a long render with plug-ins and could not be cancelled.
- **Fail when any edit happened during the render.** That would forbid working during a long render, although most edits do not touch the result.
- **Mute only the rendered clips.** MIDI clips have no mute. Splitting that case from audio items would make the result hard to predict.
- **Capture through the master.** The new track would then pass the master effects twice.

## Consequences

- Placed after effects at 0 dB on the same routing, the new track sounds as the original did. Unit tests hold tracks, groups and the master within 0.00001 of full scale.
- A group rendered after effects lands on a new track that goes straight to the master.
- Sends from a rendered track are copied with their level, tap and switch ([ADR-076](0076-several-sends-per-track.md)). The audio after effects already carries the fader, so a send before the fader takes the gain of the fader back. Its pan and volume automation stay in the audio and reach that send too.
- Live clients and the musician share one render or export at a time. A second request gets `busy`.
