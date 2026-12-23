# Device providers

[ADR-016](../decisions/0016-device-provider-boundaries.md) establishes the extension boundary. The [dependency graph](../agents/architecture.md) and its CMake checks govern target direction.

## Identity, state and availability

A track ID addresses its instrument slot independently of MIDI sources, placements and notes. Type IDs use a stable provider namespace and device key, such as a package-owned qualified identifier. Display labels and selector positions have no persistence meaning. Schema versions belong to the provider.

A slot has at most 512 sorted, uniquely addressed parameters with boolean, signed 32-bit integer or finite double values. Choice descriptors constrain integer values to explicitly declared options. Sparse providers can expose 2,048 descriptors independently of those explicit values. Dense providers must fit the slot. The catalog estimates descriptions at 8,192 bytes per provider, 320 per parameter, 48 per choice and twice the field and choice text bytes. It admits 16 MiB per provider and 128 MiB per session, with at most 256 KiB for one parameter or for all operations of a provider, and rejects excess registrations before publication. Replies have their own budgets ([ADR-060](../decisions/0060-device-description-budgets.md)). The opaque byte payload is limited to 256 KiB per slot. Its immutable backing is shared across in-memory snapshots and copied when output is serialized. The previous limit was 8,192 bytes. The document admits 16 MiB of logical device state across all slots, charged by type and IDs, fixed per-entry weight and opaque bytes. Format 6 uses [bounded records](project-formats.md), including up to eight named audio bindings. A slot with empty type and schema zero is unassigned and uses the composition default when present. New tracks in the desktop and headless compositions acquire that default's explicit type.

Structural validation is independent of installed implementations. The catalog resolves the type and schema, fills newly added defaults, invokes any registered schema migration and validates values and cross-field or opaque state before processing or provider-backed mutations. Reads and saves preserve the admitted raw state; compatibility conversion or an explicit edit can produce a new provider schema. Gain, pan, routing context and MIDI edits remain available when a provider is absent. The generic editor and mixer identify the unavailable type. Playback preserves the arrangement timeline and produces silence for unavailable tracks. Production stereo render fails with a missing-device result for an arranged track it cannot process. Historical mono render plays the MIDI through its explicitly installed compatibility processor.

## Control and audio lifecycle

The desktop and CLI receive catalogs from their composition roots. Static native descriptors retain their existing lifetimes. Admitted runtime registrations append immutable owned descriptors. Each catalog copy pins the view and storage seen by a preparation or job. No project file, transaction, API tool or device ID installs code. Providers are explicitly trusted native C++ modules or locally admitted adapter registrations. A provider with an opaque configuration can supply its initial state and opt into sparse overrides. [Windows VST3 contract](vst3-instruments.md)

The engine resolves and prepares instruments outside the callback. A provider receives sample rate, pitch, velocity and held frames and returns a prepared operation with a declared total frame count. The host supplies the exact TIME-001 note start and end, enforces each device's declared tail bound, and admits at most 64 concurrent occurrences. Playback and local production export support 262,144 sounding occurrences in the prepared schedule. Retained analysis jobs keep the 8,192-occurrence bound. The existing tail default is two seconds and the maximum opt-in is 120 seconds. Cancellation remains checked around offline preparation and blocks. The mixer invokes a provider operation once per intersecting voice and block, with blocks bounded to 256 frames in the production path. Providers add to the supplied mono span at an absolute occurrence offset. They may keep immutable prepared resources and bounded working state inside a block. Seek, replacement and excerpts reconstruct from that offset. A future retained track processor must define preparation, reset, reconstruction and independently owned mutable runtime state before joining this path.

Resource-capable providers declare named audio bindings and receive only the immutable buffers resolved from the admitted snapshot. Each buffer is native-rate, interleaved audio with a shared lifetime handle. The provider owns any downmix or resampling during playback. See [ADR-018](../decisions/0018-device-audio-resources.md) and [audio assets](audio-assets.md).

Arrangement plans and preview notes are published with generation and hazard checks. The application thread prepares and retires them. Stop, device restart and project or context changes invalidate the old preview. Session snapshots and provider descriptors are immutable across offline jobs. Device meters remain ephemeral, while mixer coefficient changes reuse the existing schedule.

## Ownership audit

The workspace verification implementation lives in `tests/desktop` and is compiled for test builds. Discovery inventories come from the command registry and the active device catalog, with dedicated adapters for frozen profiles. MIDI quantization, stereo PCM and waveform/peak calculations remain core operations with fixed, documented semantics. General audio analysis extensions, sample assets, retained track processing and external plugin scan and hosting have their own roadmap entries and lifecycle requirements.

## Add a provider

1. Add a module under `providers/` and link its target to `kj_device_contracts`. Declare a stable qualified type ID, schema version, parameter IDs and descriptor table in the module.
2. Implement preparation, an offset-aware bounded block processor, and any needed validation or state migration. Add provider tests for defaults, invalid states, peak levels, release and excerpt equivalence.
3. Register the static descriptor in `apps/composition/devices.cpp` and link its target to `kj_application_devices`. Extend a test composition separately for a test-only device.
4. Run CTest labels `architecture`, `contract`, `persistence`, `audio` and `desktop`, then the scoped SDK client. The generic project, commands, format writer, API, audio host, transport, editor, mixer and MCP adapter require no provider-specific changes.

The third-provider proof adds `tests/providers/test_provider.hpp`, `tests/providers/test_provider.cpp`, `tests/providers/provider_tests.cpp`, `tests/providers/desktop.cpp` and `tests/mcp/provider_workflow.py`. Registration and execution use `tests/CMakeLists.txt`, `cmake/KJDesktop.cmake` and `.github/workflows/ci.yml`. The test catalog includes a boolean, a continuous amplitude and a sparse choice with values 7, 32 and −4. The normal application catalog ships only the explicitly composed production providers.

## Retained track extension

[ADR-021](../decisions/0021-retained-processors.md) adds an exclusive stereo track factory with [optional stage affinity](processor-lifecycle.md). Only verification compositions register retained providers. The native production catalog remains unchanged.

Static [stereo effects](../decisions/0024-serial-routing.md) register through DeviceCatalog before publication. Providers own their descriptor, initialization, checked range and memoryless sample kernel. See [Drive](../../providers/native/drive/drive.cpp) and [composition](../../apps/composition/devices.cpp). A second effect meeting this contract requires provider, registration and verification changes only. Native processor effects (`kj.gate`, `kj.compressor` with 0 to +24 dB makeup gain, `kj.filter`, `kj.eq`, `kj.delay`, `kj.reverb` in `providers/native/mix/mix.cpp`, `kj.limiter` in `providers/native/limiter/limiter.cpp`, and `kj.distortion` in `providers/native/distortion/distortion.cpp`) register as retained processor effects in `apps/composition/devices.cpp` and report any look-ahead or oversampling latency through `ProcessorTiming::latency`.

## Programmability contract

Owner direction of [December 20, 2026](../reference/owner-direction-2026-12-20.md): an agent discovers and manipulates a device with the same musical depth as a musician, through stable musical semantics rather than private functions, DSP internals or code invocation. This applies to instruments, samplers, effects, analyzers and future third-party extensions. Every exposed mutable parameter must provide the fields below. The status column was audited at 79bfdad and updated for DEVICE-001.

| Required | Current contract | Status |
| --- | --- | --- |
| Stable identifier | `id`, unique per provider and schema | Met |
| Human-readable name | `label` | Met |
| Semantics | `description`, plus `group` and `binding` hints and the `note` unit ([ADR-039](../decisions/0039-device-parameter-semantics.md)) | Met for native providers; hosted VST3 parameters have no description |
| Data type | `type`: boolean, integer, continuous, choice | Met |
| Current value | `devices.tracks` and `resources.tracks` instrument state; `routing.list` processor insert state | Met |
| Default value | `default` | Met |
| Valid range | `minimum`, `maximum` | Met |
| Unit and resolution | `unit`, `step` | Met. Units are free text, not a closed vocabulary. |
| Enumeration choices | `choices` with value and label | Met |
| Validation constraints | Range and choice checks, plus `constraints` relating two numeric parameters (for example Sampler `start` less than `end`). The provider's `validate` enforces them; a `[coverage]` test checks that each published strict constraint is enforced | Met. Rules over more than two parameters stay unpublished |
| Parameter dependencies | `activeWhen`: conditions on boolean, integer or choice parameters that must all hold (for example loop bounds act only in Sustain loop with one slice) | Met |
| Real units | `scale` (`linear`, `logarithmic`, or `quadratic` when the range starts at zero) with `unit`, so values, automation and knobs use Hz, ms or dB; `normalized` for plug-in positions. Changing a meaning needs a schema bump with `migrate` and `migrate_automation` ([ADR-053](../decisions/0053-device-parameters-in-real-units.md)) | Met |
| Steps of a pattern | `bank` on numeric parameters: generic editors draw one row of faders per bank | Met |
| Project grid | `ProcessorContext::clock` converts ticks and frames through the tempo map during `process()`; check for null ([ADR-054](../decisions/0054-grid-effects-and-automation-shapes.md)) | Met |
| Sidechain | `key_input` on an effect whose detector can follow another channel; read `ProcessorContext::key_left` and `key_right`, or the input when they are empty ([ADR-055](../decisions/0055-sidechain-keys.md)) | Met |
| Automation support and limitations | `automatable` on every parameter and one `automation` entry per device type with encoding and limits. Continuous processor-effect parameters are automatable unless the provider opts out, and so are continuous and integer instrument parameters. An instrument with prepared notes sets `response` on its pitch and level parameters, sets `modulation` and builds notes with `PreparedNote::make_modulated`, so that bends, expression and automation move sounding notes; other parameters are read at note start ([ADR-058](../decisions/0058-instrument-automation-and-midi-controls.md)), and `automation.set` enforces the flag | Met; instrument automation remains AUTO-001 |

Higher-level device operations that are more than parameter writes use the provider-defined operation contract of [ADR-036](../decisions/0036-provider-semantic-operations.md): set `InstrumentProvider::operations` to a table of `DeviceOperation` entries, each a `mutation` (a pure function returning the new device state) or a `query` (returning its declared results), with typed arguments, prose preconditions and `reads_audio` when it needs the bound audio. Discovery publishes them as `operations` under the device type; clients run mutations with `devices.invoke` or `inserts.invoke` and queries with the live `devices.query` read (MCP `kj_query` kind `device_operation`) or `kj-headless device-query` and `insert-query`; a query that reads audio also needs `audio.analyze`. Reuse parameter transactions where they suffice: one atomic batch of `devices.set-parameter` commands already sets a frame-exact sample window or a pair of loop bounds. Each value is range-checked as it applies; the provider's cross-field rules (`validate`, published as `constraints`) apply once to each touched device's final state in the batch (DEVICE-002), so interdependent edits need no particular order and a batch whose final state breaks a rule fails atomically.

`[coverage]` in `tests/unit/coverage.cpp` checks every registered parameter of the application catalog for the met rows above, and that each one is writable through the text API and readable through the public state. It also requires a description on every parameter and checks published constraints against `validate`.
