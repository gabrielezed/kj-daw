# ADR-133: A change in one version goes to the others by its settings

- **Status:** Proposed, in development for VARIANT-004 (#287 C)
- **Scope:** Copying chosen settings of a sound between its variants

## Context

After a fix in the main mix, such as a removed resonance, the vocal up and the instrumental need it too. By hand this means switching to each version and typing the same values. Copying the whole sound would erase what makes each version different ([specification](../specifications/19-variants-and-history.md#mixing-and-mastering)).

Live consoles answer with a choice of settings and a range of scenes (Yamaha Global Paste), and photo editors with a list of settings and a selection of pictures. Both leave the musician to remember what changed, and they overwrite values that the other scene has on purpose.

## Decision

1. **The unit is a setting.** A sound is a set of named settings: fader, pan, a send, an effect, one parameter of an effect, an automation lane. The state of a plug-in that KJ cannot read is one setting. Labels and preset names are not settings.
2. **The source is what plays now and the targets are versions that wait.** What is heard does not change.
3. **The list is found, not remembered.** It holds the settings that differ now. The undo steps give the order, last change first, and the area worked on last is lit at the start. Without undo steps, as after opening a project, all differences are listed and none is lit.
4. **A value chosen on purpose stays.** When a target holds a value that the source had before the change, nobody chose it there, and it follows. Otherwise the list shows that the version keeps its own value, and it changes only when its own lamp is lit.
5. **One public operation for one channel and one target,** `variants.send-settings`, with setting names from the read `variants.sound-differences`. The desktop composes several into one transaction and one undo step.

## Consequences

- The project format does not change. The names of settings belong to the API and not to the file.
- An effect that is missing in the target is copied whole, with its place in the chain. A setting inside an effect that the target does not have is refused.
- Whether a value was chosen on purpose is a judgement from the undo steps. After reopening a project KJ cannot make it, so it lights nothing.
- Notes, items and takes are not sent: this covers the sound only.

## Alternatives considered

- **The three-way combination of ADR-042.** It needs a common ancestor, which variants of a sound do not keep, and it works on whole projects.
- **Linked settings that always follow.** A hidden link makes a later change in one mix alter another that the musician finished.
- **Copying whole channels.** It is simple, and erases the differences the versions exist for.
