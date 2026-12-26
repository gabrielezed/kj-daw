# ADR-096 | Project audio in effects

Status: proposed, implemented for MIX-011 ([#237](https://github.com/gabrielezed/kj-daw/issues/237)). The owner asked for the IR Loader on December 26, 2026.

**Context.** An instrument can take audio of the project through a binding ([ADR-021](0021-retained-processors.md), [ADR-088](0088-audio-in-running-instruments.md)). Effects could not: `DeviceCatalog` refused an effect with bindings, and no operation, record or read held them. A convolution needs an impulse response, which is an audio file.

**Decision.**

- **The same bindings.** An effect declares `audio_bindings` as an instrument does. `inserts.bind-audio CHANNEL SLOT BINDING ASSET` sets one on a track, a group or the master, and asset `0` clears it. It checks the name, the asset and its channels like `devices.bind-audio`.
- **Always optional.** The catalog refuses an effect with a required binding. A new effect starts empty and must already work, so an insert never waits for a file.
- **Playback goes on, export does not.** When the audio of a binding is missing, the effect plays without it. An export would write a wrong file without telling anyone, so it fails and names the binding, the effect and the channel. A bypassed effect does not stop it.
- **A running effect keeps running.** A provider with `in_place_audio` gets new audio through `RetainedProcessor::deliver_audio` and has to change without a click. The schedule is not rebuilt, so tails and other effects go on. For every other provider a changed binding starts a new instance.
- **Audio in use is one question.** `uses_audio_asset` includes the inserts of tracks, groups and the master. Removing an asset, the asset list and collecting files all ask it.
- **Reads, plans, comparison and combination** treat the bindings like those of an instrument: `audioBindings` in `routing`, `audioBindings` in discovery, `audio` in a project description, `state.audio.NAME` in a comparison.
- **Format 29** adds `insert-audio NAME ASSET_ID` after the device records of an insert.
- **The desktop** shows a picker for each binding in the generic editor and gives it to a dedicated panel. Dropping a file imports and binds it in one undo step.

**Alternatives.** Storing the samples inside the state of the device would hide them from the asset list, from Save As and from agents. Rebuilding the schedule for each new file is what instruments did before ADR-088, and it cuts reverbs.

**Consequences.** An earlier KJ refuses format 29. A preset still leaves bound audio out ([ADR-079](0079-device-presets.md)), so a saved IR Loader preset has no IR.

**Evidence.** `tests/unit/convolver.cpp` binds, clears, undoes, saves, reopens, plans and combines on a track, a group and the master, loses a file, and changes the file of a running effect. `tests/integration/headless.cmake` migrates `lantern-crossing-v28.kj` with identical audio. `tests/mcp/test_field_coverage.py` compares the record with its public read.
