# KJ

KJ is a native, programmable Digital Audio Workstation in development. The current engineering baseline runs headlessly and supports transactional MIDI arrangement editing, versioned project files and an offline reference render. [Current state](docs/agents/current-state.md)

## Build and exercise the baseline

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
```

Windows WinLibs users can follow the [environment setup](docs/agents/environment.md) to add installed tools to the current shell. Use the same binary without `.exe` on Linux. Tests fetch a pinned Catch2 archive. The `headless-only` preset builds without test downloads.

## License

KJ is licensed under the [GNU Affero General Public License, version 3 only](LICENSE) (AGPL-3.0-only).

[Product vision](PROJECT_VISION.md) · [Contributing](CONTRIBUTING.md) · [Specifications and traceability](docs/specifications/README.md) · [Dependencies and license status](THIRD_PARTY_NOTICES.md)
