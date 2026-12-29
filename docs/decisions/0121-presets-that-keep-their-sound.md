# ADR-121 | Presets that keep their sound

Status: proposed, implemented for [#249](https://github.com/gabrielezed/kj-daw/issues/249) and [#210](https://github.com/gabrielezed/kj-daw/issues/210). It replaces the rule about bound audio in [ADR-079](0079-device-presets.md).

**Context.** A preset left out the audio of its device, because that belongs to one project. A Drum pad, a Sampler or an IR Loader without its recording is not the sound that the musician saved. The [sample library](0115-sample-library.md) now keeps sounds outside the projects under their SHA-256.

**Decision.**

- **The preset names its sounds, and the library holds them.** Saving records the audio binding, digest and name of each sound, and keeps one copy in KJ's own folder, `KJ/Samples`. That holds also when the sound came from a folder that the user added, because such a folder can be on a disk that is not there later.
- **Applying is still one edit.** `devices.apply-preset` and `inserts.apply-preset` bind the asset that the project already has with that digest, or add it from the library, in the same transaction and undo step. New assets are in `createdAssets`.
- **A sound that is gone does not stop the settings.** They apply, the slot keeps the audio it has, and `missingSounds` in the reply names what is missing. The desktop says it in the status line. A preset without sounds, such as every older one, leaves the audio of the slot as it was.
- **It works for every device with an audio binding.** Nothing names a device.
- **Agents need the permissions of the library.** Saving a device with audio needs `library.add`, and applying a preset that keeps a sound needs `library.read`. Without `library.read`, lists show only `keepsSound`, not which sound.
- **The file changes only when it must.** A preset with sounds is a `KJ-PRESET 2`, which an older KJ leaves out of its list. Without sounds it stays `KJ-PRESET 1`.

**Alternatives.** Audio inside the preset file would repeat a recording for each preset and hide it from the library. A reference to the original file would break when it moves. Refusing a preset whose sound is gone would lose settings that are still good.

**Consequences.** Removing a sound from the library does not look at the presets that use it. The file is in the `Removed` folder, and moving it back repairs them. Preset files of other hosts carry no sounds of KJ. Saving needs the audio to be available in the project.

**Reconsider** a warning before removing a sound that presets use.

**Evidence.** `tests/unit/presets.cpp`, `tests/integration/headless.cmake` and `tests/mcp/import_workflow.py`.
