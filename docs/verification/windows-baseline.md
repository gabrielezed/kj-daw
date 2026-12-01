# Windows baseline verification

**Run date:** 2026-12-01. **Source:** clean checkout at `dcad602849143bcf70bc3e2f0b81faf3cdd2d10c` on `codex/refoundation`. **Environment:** Windows 11 Pro x64 build 26200, WinLibs GCC 16.2.0 with UCRT/POSIX threads, Ninja 1.13.2, CMake 4.4.4. Catch2 v3.8.1 download was checked by the pinned CMake SHA-256.

## Results

| Status | Check | Result |
| --- | --- | --- |
| PASS | Clean Debug and Release rebuilds with warnings as errors | All targets built |
| PASS | Debug and Release CTest | 5/5 groups each, including CLI integration |
| PASS | Catch2 suite in both configurations | 10 cases and 55 assertions each |
| PASS | Dependency-free headless-only build | All production targets built with testing disabled |
| PASS | Project, command and file checks | Stale writer and rollback, all ten commands, UTF-8 name/path, undo/redo and ID non-reuse, malformed input, preview/commit/reopen equality and failed publication preserving destination |
| PASS | Offline audio | Onset and trailing silence at expected frames, velocity and summation, repeated render; independent ffprobe confirms mono PCM16 at 48 kHz and 213,333 frames |
| PASS | Documentation and source audit | 100 relative document links, clean diff check, verified archive tag and byte-identical dossier blob, no change to LICENSE |
| PASS | Reference benchmark runner | Five warm runs, median 27.172 ms wall-clock on this host. Includes CLI startup, fixture load and WAV publication. |
| FAIL | Final execution | None |
| NOT RUN | Linux, MSVC, sanitizers, hosted CI | Workflow configured. Local run used Windows GCC. |
| NOT RUN | Device, real-time, plugin, scripting, MCP, audible and owner tests | No implementation or acceptance claim for these paths |
| BLOCKED | Desktop build and visual acceptance | Framework distribution decision required. No GUI was launched, and no screenshots were captured. |

The initial integration check for the UTF-8 CLI fixture revealed a CMake output-decoding mismatch. The test runner now explicitly decodes child output as UTF-8 and passes on the clean source above.

## Commands and provenance

Executed with the toolchain PATH from the [environment guide](../agents/environment.md). The same configure and clean-build commands ran for `debug`, `release` and `headless-only`.

```powershell
cmake --preset debug -DCMAKE_CXX_COMPILER=c++
cmake --build --preset debug --clean-first --parallel 5
ctest --preset debug --output-junit "$PWD/.local/reports/debug-tests.xml"
& .local/build/debug/bin/kj-tests.exe --reporter compact
./tools/check-docs.ps1
git diff --check archive/raylib-prototype HEAD
$kj = ".local/build/headless-only/bin/kj-headless.exe"
& $kj --version
& $kj discover
& $kj apply tests/fixtures/evening-study.kj tests/fixtures/evening-variation.kje .local/reports/verified-variation.kj
& $kj validate .local/reports/verified-variation.kj
& $kj render .local/reports/verified-variation.kj .local/reports/verified-variation.wav
ffprobe -v error -show_entries stream=codec_name,sample_rate,channels,duration_ts -of json .local/reports/verified-variation.wav
./benchmarks/reference-render.ps1 -Executable $kj -Iterations 5
```

Per-configuration configure/build logs, JUnit reports and SHA-256 manifests from `tools/build-evidence.ps1` are in `.local/reports`.

| Artifact | SHA-256 |
| --- | --- |
| Debug CLI | `118eade9ddc08779cb930f861e57b8d5f5002b29c26b8b93fdd680e26267ff60` |
| Release CLI | `6abc05ce011280b376e151eb54367d386b62aa02f1d1a81d3c303ade7b72c806` |
| Headless-only CLI | `aa9e22006410df44e56542a3ebbc37b12c56e9cad58cef049a5fa560750abd42` |
| Edited fixture WAV, identical in Debug and Release | `aef828baea9cb07a94e1bf33d9bd16a6e7cd4327aed76a25ebc1f5f6f41544c9` |

Binary hashes identify the built artifacts. A byte-reproducible executable across directories, build times or toolchains has not been established.
