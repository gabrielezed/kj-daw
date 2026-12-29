# ADR-079 | Device presets in a library of the user

Status: proposed, implemented for [#111](https://github.com/gabrielezed/kj-daw/issues/111), PRESET-001.

**Context.** KJ stores the complete state of each device in the project, but nobody could reuse it elsewhere, and clients saw only its size. Vendor preset libraries use private formats, so KJ needs presets of its own that work for every device.

**Decision.**

- **One library per user, outside the project.** A preset must be usable in another project, so it lives in `KJ/Presets` in the user's application data, one text file each with a SHA-256 seal. `KJ_PRESETS` chooses another folder. The project format does not change: applying a preset copies its state, and removing the preset later does not touch the project.
- **A preset is a device state with a name.** It holds the opaque state and the explicit values of one instrument or insert, native or hosted. Names are unique per device type and IDs are random, so renaming keeps references. A preset leaves out the audio that a project binds to the device, but names its sounds in the library ([ADR-121](0121-presets-that-keep-their-sound.md)).
- **Applying is an ordinary edit.** `devices.apply-preset` and `inserts.apply-preset` take a preset ID in any transaction, with preview, atomic commit and shared undo. They replace the whole state, overrides included, and refuse a preset of another device type. State bytes and paths never travel through a transaction.
- **Library changes have their own scope.** `presets.manage` allows `presets.save`, `presets.rename` and `presets.remove`. Listing needs `project.read` and applying needs `project.write`. Undo does not cover the library, so a removed file moves to its `Removed` folder.
- **A preset survives a plug-in update.** A project still asks for the exact binary that wrote its state ([ADR-023](0023-vst3-instrument-admission.md)). A preset may come from another build of the same class: `adopt` checks the class and the container, and the plug-in restores it in its isolated child. `otherBuild` marks such presets in lists.

**Alternatives.** Presets inside the project would not reach another project. Storing both would need rules for two copies with one name. Exact binaries for presets would empty the library at every update.

**Consequences.** The limits of project states hold: 256 KiB of opaque state and 512 explicit values, and at most 4,096 presets. They were not measured against commercial plug-ins, so a synth with embedded wavetables can be refused with `limit`. A plug-in that cannot read the state of another build fails when KJ prepares it. Undo then restores the previous state.

**Reconsider** the size limit after measuring an EQ, a compressor, a reverb, a wavetable synth and a sampler from different vendors.

**Evidence.** `tests/unit/presets.cpp`, the headless workflow, `tests/vst3/verification.cpp` and `tests/mcp/vst3_workflow.py`. Commercial plug-ins from two vendors remain an owner check.
