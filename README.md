# KJ

KJ is a native, programmable Digital Audio Workstation in development. The MIDI workspace supports reusable patterns, track instruments, stereo mixing, transactional editing, recoverable projects and offline WAV export. A desktop-independent CLI exercises the same project operations. [Current state](docs/agents/current-state.md)

## Desktop on Windows

From an x64 MSVC developer environment with CMake and Ninja on PATH:

```powershell
cmake --preset desktop-release
cmake --build --preset desktop-release
ctest --preset desktop-release
& .local/build/desktop-msvc/kj-desktop_artefacts/Release/KJ.exe --demo
```

Omit `--demo` for an empty project. Double-click a clip for the piano roll and press Space to play. [Workspace guide](docs/design/interaction-model.md) · [Verification](docs/verification/windows-desktop.md)

Open **File → Open Copper Coast** for a three-instrument arrangement. Open **View → Mixer** or press **Ctrl+M**. Use **Track → Track Instrument…** to shape the selected track, then **File → Export Stereo WAV…** to render the mix. [Instrument and mixer walkthrough](docs/engineering/native-production.md#desktop-walkthrough)

The Windows Session menu allows a local client to read and edit the open project after musician approval. The [live-session walkthrough](docs/engineering/live-session.md) uses the PowerShell reference client and bundled demo.

MCP-compatible agents can use the same authorized session through the separate [KJ MCP adapter](docs/engineering/mcp.md). The reference includes a Codex configuration and a disposable musical workflow.

Windows clients can observe or control the [shared transport](docs/engineering/live-transport.md) with scopes approved independently of musical edits.

## Build and exercise the headless baseline

KJ saves projects with a single writer and can recover an interrupted save. Open the project for recovery choices, or use **File → Recover Project** and select its recovery folder if a first save was interrupted. The [project recovery guide](docs/engineering/project-recovery.md) also covers headless recovery.

Use **Patterns** to build reusable single-lane MIDI phrases. **File → Open Harbor Signals** opens an editable 16-bar arrangement with linked repetitions and an independent variation. See the [desktop walkthrough](docs/engineering/midi-patterns.md#desktop-walkthrough) and [format migration](docs/engineering/project-formats.md).

Use **Conductor** to edit tempo and meter points. **File → Open Lantern Crossing** opens a composition with stepped tempo, a 6/8 bridge, linked phrases and an independent reprise. Format 5 stores the maps, provider state and mix and opens formats 1–4 through copy-based migration. See the [timing walkthrough](docs/engineering/timing-maps.md#desktop-walkthrough) and [device provider contract](docs/engineering/device-providers.md).

With a C++20 compiler, CMake 3.24 or newer and Ninja on PATH:

```powershell
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
$kj = ".local/build/debug/bin/kj-headless.exe"
& $kj discover
& $kj inspect tests/fixtures/evening-study.kj
& $kj preview tests/fixtures/evening-study.kj tests/fixtures/evening-variation.kje
& $kj apply tests/fixtures/evening-study.kj tests/fixtures/evening-variation.kje .local/variation.kj
& $kj validate .local/variation.kj
& $kj render .local/variation.kj .local/variation.wav
& $kj discover-production
& $kj discover-devices
& $kj render tests/fixtures/copper-coast.kj .local/copper-coast.wav --stereo
```

Windows WinLibs users can follow the [environment setup](docs/agents/environment.md) to add installed tools to the current shell. Use the same binary without `.exe` on Linux. Tests fetch a pinned Catch2 archive. The `headless-only` preset builds without test downloads.

## License

KJ is licensed under the [GNU Affero General Public License, version 3 only](LICENSE) (AGPL-3.0-only).

[Product vision](PROJECT_VISION.md) · [Contributing](CONTRIBUTING.md) · [Specifications and traceability](docs/specifications/README.md) · [Dependencies and license status](THIRD_PARTY_NOTICES.md)

On the authorized Windows session, API-004 supports temporary revision and candidate renders with mono or stereo peak, RMS, saturation and compact waveform analysis. See the [MCP workflow](docs/engineering/mcp.md) and [audio contract](docs/engineering/render-analysis.md). The headless equivalent for a saved project is `kj-headless analyze PROJECT [START_TICK END_TICK] [--stereo]`.
