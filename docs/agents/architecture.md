# Ownership and dependencies

An arrow in the table means the row imports the listed dependency. The CMake target graph is the executable record.

| Target | Direct dependencies | Owns |
| --- | --- | --- |
| foundation | C++ standard library | Units, typed IDs, error codes, bounded record parsing |
| signal | foundation | Musical analysis of recorded samples and comparison of two sounds, shared by audio jobs, the sample library and providers |
| device_contracts | foundation | Bounded device values, descriptors, catalog, prepared notes and retained processor interfaces |
| compatibility | device_contracts | Frozen numeric identities and historical format 1–4 mappings |
| project | device_contracts | Canonical value model, ownership and structural invariants |
| commands | project, Threads | Serialized edits, base revisions, snapshots and bounded history |
| api | commands, signal, compatibility | Descriptor-backed discovery, typed and text operation readers, project queries (including written-notes key analysis) and legacy alias adapters |
| platform | foundation, Windows security/I/O and Threads for desktop IPC | Native writer ownership, durability operations, staged replacement, local named pipe and helper processes |
| media | project, platform, Threads | Checked local byte input, optional desktop conversion, PCM and float WAV decoding, digest verification and shared immutable audio backing |
| persistence | project, media, signal, platform, compatibility | Versioned project state, managed asset publication, historical project decoders and recoverable publication |
| audio | project, signal, platform, Threads | Occurrence scheduling, provider block dispatch, stereo mixer, signal analysis, offline worker and WAV sink |
| reference_sine, poly_synth, sampler, wave_synth, drum, drive, mix, equalizer, compressor, limiter, multiband, distortion, convolver | device_contracts; sampler also signal | Independent production instrument and effect descriptions, validation and processing |
| application_devices | device_contracts, reference_sine, poly_synth, sampler, wave_synth, drum, drive, mix, equalizer, compressor, limiter, multiband, distortion, convolver | Explicit static product catalog |
| script_protocol | foundation, headers only | Frame codec between KJ and `kj-script`, compiled into both |
| scripting | script_protocol, api, audio, platform, Threads | Script runs: process, deadlines, checked calls, `kj` binding, listening, report and annotations |
| kj-script (separate process) | pinned Lua, script_protocol sources | Lua state, library allowlist, memory and time limits, Linux sandbox. No KJ library |
| headless | api, persistence, media, audio, scripting, application_devices | Process composition, arguments and exit status |
| vst3_adapter (Windows x64 desktop only) | device_contracts, Windows API and pinned JUCE hosting and cryptography linked at composition | Scanner, local binary admission, stable ABI identities, opaque presets, original editor and retained VST3 processing |
| desktop (optional) | api, persistence, media, audio, application_devices, JUCE GUI basics and audio devices, platform on Windows, vst3_adapter on Windows x64 | Native lifecycle, examples menu, workspace session host, authorization gateway and transport/device adapters |
| MCP worker (separate process) | Official Go MCP SDK, x/sys Windows bindings, live protocol 1 | stdio, tools generated from discovery, record encoding, bounded pipe client, private grant and request lifecycle |

The control domain owns snapshots and commands. An offline renderer reads an immutable snapshot. Desktop control prepares native schedules and publishes at the audio block boundary. A worker prepares [retained schedules](../decisions/0021-retained-processors.md) with [declared owner stages and bounded retirement](../engineering/processor-lifecycle.md). The future graph bridge extends this boundary with prepared graph resources. Desktop and MCP are clients of the same operations. The desktop may compose registered operations but may not own a musical mutation or a project read that the registry and live gateway lack ([coverage invariant](../specifications/05-universal-api.md#full-api-coverage-invariant)). Keep DSP, graph, history, assets, transport, plugin hosting and scripting contracts in the relevant specifications until each has a substantive implementation. Split modules further when their required dependency or lifecycle differs.

Extend CMake with narrow direct dependencies. A model or command target may not import a GUI, device, scripting engine or plugin ABI. [System contract](../specifications/02-system-architecture.md)

Generic infrastructure depends on extension contracts. Provider libraries depend on the same contracts, with inverse assembly at a composition root. The [provider guide](../engineering/device-providers.md) owns state, descriptor, runtime and registration details. CMake validates direct core links. CTest audits sensitive source boundaries and links and runs a separate provider-free core. The two legacy mapping files are explicit exceptions for historical schemas and wire aliases. Demo names and file selection live at the desktop composition root. Desktop verification code and the third provider compile only for test compositions.
