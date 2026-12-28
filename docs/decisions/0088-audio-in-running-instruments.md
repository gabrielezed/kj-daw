# ADR-088 | Audio in running instruments, and sounds in groups

Status: proposed, implemented for INST-004 (#210).

**Context.** An instrument either prepared notes from its bound audio (`prepare_with_audio`, the Sampler) or ran as one instance that takes edits, automation and hits that cut each other (`create_processor`, Wave Synth). A drum that layers a sample with synthesis needs both. It also comes with 64 factory sounds, too many for one flat menu, and a musician wants to start a kit without adding tracks one by one.

**Decision.**

- **`ProcessorSetup::audio`** gives a retained instrument its bound audio, resolved as for a prepared one. The span is valid during `create_processor`. An instance that keeps samples keeps their `owner`. Effects and isolated plug-ins still have no bindings, and the catalog refuses them.
- **Missing audio does not silence the instrument.** The instance starts without it, and the plan names the track in `unavailable`. Playback goes on with what the instrument generates, and an export is refused, as for the Sampler.
- **Changed audio needs a new instance.** A running lane remembers the audio that it was made with. The next schedule adopts it only for the same audio, so an assigned or restored sample starts a new instance, and every other edit still reaches the running one ([ADR-065](0065-instruments-edited-in-place.md)).
- **An audition carries the assets of the project**, because it plays the instrument in a project of its own.
- **`ParameterChoice::group`** sorts the choices of a field. Discovery publishes it, and editors show one menu for each group.
- **An `offered` operation whose single choice is grouped is a set of sounds.** The Channel Rack then offers a new track with one of them, and a kit: the chosen sounds of a group as tracks in a new mixer group, with their lanes, in one undo step. Both send public operations only. The host knows no instrument by name.
- **A dedicated panel can place the picker and the waveform of a binding** (`DevicePanelHost::source`) and play a note (`play`).

**Alternatives.** A second creation function for instruments with audio would double every path that starts an instance. Refusing the whole track without its sample, as for a prepared instrument, would also silence the synthesized part. A kit device with 16 pads was the first proposal; the owner chose one sound per track, so that two drums are two tracks. A kit list inside the desktop would repeat what the provider already declares.

**Consequences.** `ProcessorSetup` has a new last field with a default, so existing providers compile unchanged. The Sampler could move to a running instance later, which would allow a filter and hits that cut each other. A preset left out the assigned sample until [ADR-120](0120-presets-that-keep-their-sound.md).

**Evidence.** `tests/unit/drum.cpp`: missing, changed and restored audio, adoption by the next schedule, grouped sounds.
