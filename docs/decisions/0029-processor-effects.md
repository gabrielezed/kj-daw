# ADR-029 | Processor effects in insert chains

Mixing a song needs third-party effects on tracks and groups. ROUTE-001 inserts only held static kernels with one integer value, and VST3 admission accepted only instruments.

The device catalog gains a separate effect inventory: `admit_effect` accepts a provider that can create a retained processor, declares no audio bindings and uses an ID unique across instruments, kernels and effects. At most 64 processor effects are admitted per catalog. Generic code discovers them through `processor_effects()`, `effect_defaults` and `effect_parameter`; no concrete effect identity is embedded in the core. The VST3 adapter admits classes with a stereo main input and output as effects and disables auxiliary buses.

`Insert` gains a generic `DeviceState`. A kernel insert keeps its scalar value and an empty state. A processor insert keeps value zero and a state whose type equals the insert type. Format 10 appends a stateful flag to every `insert` record; when set, an `insert-device "TYPE" SCHEMA PARAMETERS BYTES` record follows with the same parameter and `device-blob` records as track devices. Missing effect providers keep their state, order and identity and render as pass-through, like missing kernels.

API 1 adds `inserts.set-parameter channel slot parameter value` with typed `b:`, `i:` or `f:` values. `inserts.set` rejects processor inserts. Editor gestures commit one `CheckpointInsertState` transaction through the desktop, which is not part of discovery, matching instrument editor checkpoints (ADR-023). Routing discovery reports `kind` for every effect type, and processor effects add schema, publisher, version, fingerprint and their parameter descriptors. `routing.list` reports each processor insert's device state.

Playback leases one retained processor lane per active processor insert, prepared off the real-time thread. Kernels and lanes run in chain order inside the existing serial stereo mix. Tails extend the plan by at most 10 seconds. Seeking resets lane positions.

The master bus has its own chain, `Project.master_inserts`, addressed as channel 0 by every `inserts.*` operation. It runs after group summing and before the master gain. Format 10 writes a `master` record after the groups, followed by its `insert` records, only when the chain is not empty. `routing.list` ends with a `master` entry.

An open effect editor runs its own instance on the message thread. A lock-free tap copies the live input of the edited slot from the audio callback, and the editor processes that copy and discards the output, so plug-in meters and analyzers follow playback without sharing the real-time instance. Notifications raised by that processing alone are not treated as edits.

Known limits: reported plug-in latency is not compensated, seek does not clear plug-in DSP state, an editor gesture re-prepares the plan and admitted plug-ins last for the session. Reconsider for plug-in delay compensation, sidechains and multichannel buses.

## Native mix effects (#39)

Register six independent retained processors from the [native mix package](../../providers/native/mix/mix.cpp) in the application catalog. Normalized continuous values follow the existing automation domain. Descriptions publish each physical mapping. Gate and Compressor use stereo-linked peaks. Filter selects low, band or high pass by thirds. EQ provides one bell per instance. Delay and Reverb allocate history at activation and clear off the audio thread. Their conservative ten-second tail may extend silent exports. Keep the memoryless Drive identity unchanged for saved projects. Revisit after listening and timing validation.
