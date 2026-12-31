# ADR-128: Variants of the sound

Status: in development under VARIANT-001. The model, the project format, the operations and the reads work. The switch in the mixer follows. It completes the second half of [ADR-118](0118-variants-of-parts.md), which already separates playing from sound.

## Context

A second mix must keep everything that a mix is: fader, effects with every plug-in setting, sends and automation. It must not touch what the musicians played. A project with a hundred plug-ins can hold tens of megabytes of settings, so another mix must not double the file, the memory or the time of an edit.

## Decision

- **The sound of a channel is one part over the whole song.** A `SoundPart` names a track, a group or the master, its active variant and the sounds that wait. The sound of a track is its instrument with label, effects, bypass of the chain, sends, output, fader, pan, polarity and the automation of fader, pan and effects. A group and the master have effects, fader and automation. Sounds and parts share the list of variants, their names, colors and limits.
- **A mix is the same variant on several channels.** `variants.try-sound` takes a list of channels or `all`. `variants.select-sound` chooses one variant on those of the listed channels that have it, so one channel can go back alone. A channel that is added later has no versions yet and stays as it is.
- **Mute, Solo, name, folder, inputs and MIDI ports are not part of a sound.** Mute says whether a track plays, in every mix.
- **Automation of the instrument belongs to what a track plays**, as ADR-118 says. When the chosen sound has another instrument, these lanes sleep: the track and the takes that wait keep them with the type of their instrument, and they play again when that instrument returns. They are removed when no sound of the track has the instrument any more. A track without variants behaves as before.
- **A sound that waits is immutable and shared.** Copies of the project hold one pointer to it, so an edit or an undo step copies nothing of the other mixes. It is checked when it is made. Later checks compare only its references with the project.
- **The file names what is equal.** An instrument, an effect or a lane that equals the one that plays or one of an earlier version is written as `same-instrument`, `same-insert` or `same-automation` with that version. A new mix costs a few lines for each channel until something changes.
- **What disappears is released without a refusal.** Nobody sees the routing of a sound that waits. When its group is removed it plays into the master, its send to that group is removed and a key or note source returns to the effect itself. A track that moves into a folder takes the output of every sound with it, by the rule of the one that plays.

## Limits

The sounds that wait hold at most 1,000,000 settings and points and 64 MB of opaque plug-in state, where equal states of one origin count once. A part and a sound have at most 32 versions. The limit of 16 MB for the devices that play now counts effects as well as instruments when a project is edited. Before, KJ could save a project that it then refused to open.

## Consequences

- Project format 37. Projects without sound variants change only in the header.
- `variants.sounds` lists the versions of each channel and `variants.sound-content` gives their complete settings. The bytes of an opaque state stay with their provider, as in every read. `automation.list` marks a lane that sleeps with `asleep`.
- An operation on an effect or a send that waits names its variant and the operation that chooses it.
- Choosing a sound changes plug-in instances like any other edit. Side by side listening without a restart is VARIANT-004.
- Combination of two songs works inside each sound ([ADR-137](0137-combination-inside-versions.md)).
