# Windows immutable audio and sampler verification

The candidate was built from clean source `da04dd856b5d6df31ff33a08772ce69b8c08f3a7` on `codex/audio-assets-sampler`, based on integrated [PR #7](https://github.com/gabrielezed/kj-daw/pull/7) at `f592478b16fc32bbb74cb965d487c3a7674cbd73). The increment is in [draft PR #8](https://github.com/gabrielezed/kj-daw/pull/8). Windows x64 build 26200 used MSVC 19.44.35230 Release, Windows SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4 and Ninja. Headless Debug used GCC 16.2.0. KJ reports product version 0.1.0-alpha.5 and uses format 6. The operation version remains 1.

| Candidate artifact | SHA-256 |
| --- | --- |
| `.local/build/audio-assets-desktop/kj-desktop_artefacts/Release/KJ.exe` | `5149112e307a2ae07fb46d9b89faf0f00f07889ccd762a24779559bc85be9e54` |
| `.local/build/audio-assets-desktop/bin/kj-headless.exe` | `8d87f5147e38c07192ac159ac7f3c898997f8a9faf023d517801807f4ad1a0f7` |
| `.local/build/audio-assets-debug/bin/kj-headless.exe` | `53e462fc608845c769441030f6723300e586904bc8f8b5a7e2eb430e6450dbcb` |
| After Hours stereo PCM16, 48 kHz | `c62441d5679c0a3cb3ce1eef481b742e087da67dd8ae420b208e5f2873886109` |

| Check | Status | Evidence |
| --- | --- | --- |
| Windows local build and CTest | PASS | MSVC Release 16/16 and GCC Debug 10/10. JUnit files are `candidate-desktop.xml` and `candidate-headless.xml` in the respective build directories. |
| Media import and storage | PASS | Known SHA-256 vectors, PCM8/16/24/32 and extensible stereo, invalid and truncated media, oversized input, local path alias and traversal rejection, concurrent bounded import, manifest pagination, duplicate backing, undo/redo and retained snapshots. |
| Process interruption and portability | PASS | First save and Save As after external source removal, asset staging and object publication interruption, ready candidate blocked on missing media, exact-content restore, corrupt and missing diagnostics and byte-identical production after restore. |
| Format and output compatibility | PASS | Formats 1–5 and retained golden inputs. Evening Study, Harbor Signals and Lantern Crossing reference mono WAV plus Copper Coast stereo WAV matched the [ARCH-001 candidate](windows-device-providers.md) by SHA-256. Copper Coast SHA-256 is `96ac0c94d5a445d933f646519b033d2e8117a02d727e89f31389e9732b989c0f`. Historical CLI discovery output matched for all three previous CLI profiles. |
| Provider extension boundary | PASS | CMake direct-link checks, sensitive source scan, provider-free executable, test-only device in the real generated editor and its independent SDK workflow. A separate generic resource probe received an immutable declared audio input and passed missing-state, removal and serialization checks. |
| Sampler DSP | PASS | Root, octave up/down, rate conversion, fractional interpolation, bounds, gated release, oversampling a one-frame source, velocity, same-pitch overlap, offset excerpts and shared backing. Production round-trip export remains sample-identical. |
| Desktop component workflow | PASS | Asynchronous import from a supplied local file selection, actual listed media, search, rename, native JUCE controls for assignment, piano-roll editing, production signal, Save As, reopen and export. Captures used the active light and dark workspace at 100% and 150% image scale. |
| Native peer input | PASS | Dedicated Win32 desktop at 96 DPI opened Assets, selected a sample and toggled the panel using mouse messages. The same probe inserted two MIDI notes through the native peer. |
| Independent MCP and direct IPC | PASS | The SDK authorized against a real desktop, paged asset identities, discovered the provider and bindings, composed a track and phrase from generic operations, evaluated a candidate, matched committed measurements, observed the mixer UI and undid the edit. The SDK stdio and adapter tests, independent third-provider, production, timing, pattern, transport and render-analysis workflows also passed. |
| Audio device callback | PASS | Short silent observation with the Windows USB output. The signal was present for an imported sample and the five-track project while the latter rendered offline concurrently. |
| Actual native file chooser interaction and multi-DPI accessibility | NOT RUN | Component import exercised the worker with disposable selected input. 150% captures represent image scale. |
| Owner musical workflow and actual Codex host consent | NOT RUN | Use the [desktop walkthrough](../engineering/native-sampler.md#desktop-workflow). Independent SDK approval is isolated test evidence. |
| Sustained callbacks and physical power-loss durability | NOT RUN | The short device probe and process interruptions are the exercised cases. |
| Remote approval for external paths | BLOCKED | No remote external-file selection capability is implemented. Local desktop and CLI admission remain available. |

## Numerical results

After Hours produced 879,396 stereo frames. The left/right linear peaks were 0.306305 and 0.298248, with RMS 0.029714 and 0.030064. Neither channel clipped. Independent candidate and committed analysis matched exactly, including each channel's waveform bins. The callback probe observed the following timings at 48 kHz, with a 10,000 µs nominal deadline and zero measured deadline misses.

| Audio workload | Callbacks | p50 / p99 / maximum |
| --- | ---: | ---: |
| One imported sample track | 40 | 3 / 13 / 13 µs |
| Four sample tracks and Poly Synth, with concurrent stereo render | 93 | 14 / 25 / 25 µs |

The five-track offline render took 24 ms inside the running desktop. These are execution-time samples from one device and host.

## Generic source changes

| Contract or role | Files and justification |
| --- | --- |
| Typed identity and project ownership | `modules/foundation/include/kj/foundation.hpp`, `modules/project/include/kj/assets.hpp`, `modules/project/assets.cpp`, `modules/project/include/kj/project.hpp`, `modules/project/project.cpp` own identity, trusted backing, metadata, deduplication invariants and validation of references independently of device availability. |
| Decoder and digest | `modules/media/asset_media.cpp`, `modules/media/include/kj/asset_media.hpp`, `modules/media/sha256.cpp` verify and decode local media before admission. |
| Recoverable managed storage | `modules/persistence/include/kj/persistence.hpp`, `modules/persistence/persistence.cpp`, `modules/persistence/project_storage.cpp`, `modules/platform/include/kj/project_file.hpp`, `modules/platform/project_file.cpp`, `modules/platform/atomic_file.cpp` add format 6 and stage and verify media before making it authoritative. |
| Shared edits and API | `modules/commands/include/kj/session.hpp`, `modules/commands/session.cpp`, `modules/api/include/kj/api.hpp`, `modules/api/api.cpp`, `apps/headless/main.cpp` admit only locally verified handles and expose shared undo, resource assignment, discovery and asset queries. |
| Audio preparation | `modules/device_contracts/include/kj/devices.hpp`, `modules/device_contracts/devices.cpp`, `modules/audio/include/kj/playback.hpp`, `modules/audio/playback.cpp`, `modules/audio/render.cpp`, `modules/ui/transport/Transport.hpp` resolve immutable declared inputs, manage note tails and make unavailable playback or rendering explicit. |
| Desktop actions and presentation | `modules/ui/core/WorkspaceState.hpp`, `modules/ui/inspector/InstrumentEditor.hpp`, `modules/ui/workspace/AssetLibrary.hpp`, `modules/ui/workspace/Workspace.cpp`, `modules/ui/workspace/Workspace.hpp` expose the generic library and bindings and route edits through Session. |
| External access | `modules/ui/core/LiveSession.cpp`, `services/mcp/kj_mcp/__main__.py`, `services/mcp/kj_mcp/client.py`, `services/mcp/kj_mcp/registry.py` add revision-bound reads and descriptor-backed writes through the existing scopes and gateway. |
| Build and verification wiring | `CMakeLists.txt`, `cmake/ExtensionBoundaries.cmake`, `cmake/CheckExtensionSources.cmake`, `cmake/KJDesktop.cmake`, `tests/CMakeLists.txt` and `.github/workflows/ci.yml` enforce links, isolate tests and assemble application and verification targets. |

The provider-only implementation is `providers/native/sampler/include/kj/native/sampler.hpp` and `providers/native/sampler/sampler.cpp`. Composition is in `apps/composition/devices.cpp` and `CMakeLists.txt`. Dependency enforcement is in `cmake/ExtensionBoundaries.cmake` and `cmake/CheckExtensionSources.cmake`. Its focused DSP check is `tests/unit/sampler.cpp`. Demo selection lives in `apps/desktop/examples.hpp` and `cmake/KJDesktop.cmake`, with original generated media and provenance under `tests/fixtures/after-hours`.

## Reproduce

Use the repository's Windows toolchains and place outputs in fresh verification directories where required.

```powershell
cmake --preset desktop-release -B .local/build/audio-assets-desktop
cmake --build .local/build/audio-assets-desktop --parallel 6
ctest --test-dir .local/build/audio-assets-desktop --output-on-failure --parallel 1 --output-junit candidate-desktop.xml
cmake --preset debug -B .local/build/audio-assets-debug
cmake --build .local/build/audio-assets-debug --parallel 5
ctest --test-dir .local/build/audio-assets-debug --output-on-failure --parallel 3 --output-junit candidate-headless.xml
./tools/check-docs.ps1
$desktop = '.local/build/audio-assets-desktop/kj-desktop_artefacts/Release/KJ.exe'
$headless = '.local/build/audio-assets-desktop/bin/kj-headless.exe'
$report = '.local/reports/audio-assets-sampler'
./tools/build-evidence.ps1 -Configuration 'MSVC Release' -Artifact @($headless, $desktop) -Output "$report/build-release.json"
./tools/test-native-midi.ps1 -Executable $desktop -ReportDirectory "$report/native-repeat"
$env:PYTHONPATH = "$PWD/services/mcp"
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/assets_workflow.py --desktop $desktop --reports "$report/mcp-repeat"
& $headless render tests/fixtures/after-hours/after-hours.kj "$report/after-hours.wav" --stereo
```
