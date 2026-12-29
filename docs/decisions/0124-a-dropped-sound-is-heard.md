# ADR-124 | A dropped sound is heard

Status: proposed, implemented for #249. Extends the audio bindings of [ADR-088](0088-audio-in-running-instruments.md).

**Context.** The owner dropped library sounds on tracks with a Sampler and a Drum. Each drop made a new audio track. Loading them into the Drum alone would not have helped, because its **Sample** level is 0% by default: the bound sample stays silent until somebody finds the control.

**Decision.**

- **The place decides.** One file that lands on a track whose instrument has an audio binding, or on its panel, is imported and bound there in one undo step. Everywhere else a drop makes audio tracks, as before. The desktop shows the target before the drop. Generic code looks only at the bindings of the provider.
- **A binding can name its level.** `AudioBindingDescriptor::level` is the ID of the continuous parameter that sets how loud the bound audio is. A provider sets it only when the default is silence, and the catalog refuses an unknown name. Discovery publishes it as `level`.
- **Loading raises it.** When the desktop binds audio and that parameter is at its minimum, the same transaction sets it to its maximum. Any other value stays. `devices.bind-audio` changes nothing more than the binding, so agents read `level` and set the parameter themselves.

**Consequences.** The synthetic sources of the Drum still sound under a new sample, because they can be a wanted layer. A preset or an older project does not change.

**Alternatives.** A default level above zero would change the sound of existing drums, whose files omit default values. Raising the level inside `devices.bind-audio` would hide a second edit from clients that preview exact commands.

**Reconsider** when an instrument has more than one audio binding: a drop uses the first one.

**Evidence.** `tests/unit/coverage.cpp` and the instrument drops in `tests/desktop/WorkspaceVerification.cpp`.
