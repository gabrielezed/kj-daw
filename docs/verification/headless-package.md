# Headless package verification

#338 step 1, on branch `deepseek/headless-001-package` from `37de73db` (dirty working tree). Local build: Windows 11 Pro 10.0.26300, CMake 4.4.4, Ninja 1.13.2, MSVC 19.44.35230.0, Release, `KJ_STATIC_RUNTIME=ON`, `BUILD_TESTING=OFF`. Linux x64 and a clean machine without the repository or a compiler are separate gates below.

## Built package

| Artifact | SHA-256 |
| --- | --- |
| `kj-headless-0.1.0-alpha.6-windows-x64.zip` | `1d7baa4be5ca3aec6c1b09b75f97ad24f6fb3bc9bbc9ae7eb747f2efa3b051de` |
| `kj-headless.exe` | `b04af58ef489d4822dfb850d3b5c9f900743b9d15738a54f27abd4eaec61a2d6` |
| `kj-script.exe` | `eac178fb50abf6327a4c5bd1a5d0125ebde173038ef03747f0c2de5931e80aa1` |

`dumpbin /dependents` reports only `ADVAPI32.dll`, `USERENV.dll` and `KERNEL32.dll` for `kj-headless.exe`, and only `ADVAPI32.dll` and `KERNEL32.dll` for `kj-script.exe`: no MSVC runtime DLL is needed.

## Checks

| Check | Result | Observation |
| --- | --- | --- |
| Windows package build | PASS | Headless build with `KJ_STATIC_RUNTIME=ON`; link requirements satisfied without the desktop (`userenv` is linked for the Windows script sandbox). |
| Package layout, version, checksums and notices | PASS | `tools/test-headless-package.ps1` on a clean extraction: `SHA256SUMS.txt` covers every package file and matches; `VERSION.txt` matches `kj-headless --version`; `LICENSE`, `THIRD_PARTY_NOTICES.md`, `licenses/{signalsmith,xiph,zstd,lame,lua}`, `GUIDE.md`, `skills/kj-headless/SKILL.md` and four examples are present. |
| All guide commands from the built package on Windows | PASS | The PowerShell blocks in `GUIDE.md` ran from the extracted package root under Windows PowerShell 5.1: setup and discovery, impact variations, determinism check, interface WAV/OGG, loop section and layered mix/stems all exited 0. |
| Impact with variations | PASS | Seeds 101 and 202 gave different WAVs (both 48 kHz stereo PCM16, 0 clipped); peak -5.34 vs -5.30 dBFS, integrated -18.02 vs -18.12 LUFS. Repeating seed 101 with the same script gave byte-identical WAV (`74d0637df22b1d2651c7b660aa408780763b3138136ef598de97ee8473d51c36`). |
| Interface sound | PASS | WAV and OGG renders succeeded: 20,664 frames, 0.4305 s, 48 kHz stereo PCM16 WAV, OGG begins `OggS`; peak -7.11 dBFS, true peak -7.04 dBTP, -25.36 LUFS, 0 clipped. |
| Seamless music loop | PASS | `--section Loop --tail cut` produced 480,000 stereo PCM16 frames (10 s, 4 bars at 96 BPM), peak -6.59 dBFS, -22.71 LUFS, 0 clipped. The next pass (`--range 30720 46080 --tail cut`) has the same SHA-256 `421ed81af62693c885a101a865e5b7f9925387aa1d6c6f74f3b62e61f5af9a19`, so the loop is periodic; the boundary sample transition matches the continuous render. |
| Layered track | PASS | Mix: 263,421 frames, 5.49 s, peak -6.81 dBFS, -21.92 LUFS, 0 clipped. `--tracks all --tail trim` wrote five aligned 48 kHz stereo PCM16 WAV files (`Kick`, `Hats`, `Bass`, `Chords`, `Arp`), all 0 clipped, with `addsUpToMix: true`. |
| Repeated script/render determinism | PASS | Same script, seed and arguments produced identical project and WAV hashes on Windows; tested by `tools/test-headless-package.ps1` and the guide's `Get-FileHash` step. |
| Linux x64 package | NOT RUN locally | CI job `headless-package` builds with GCC and `KJ_STATIC_RUNTIME=ON`, rejects `libstdc++`/`libgcc_s` links, packages the `.tar.gz` and runs `tools/test-headless-package.ps1`. |
| Cross-platform byte equality | NOT RUN | Windows and Linux packages are tested separately; equality of their WAV bytes was not measured or assumed. |
| Clean machine without repository or compiler | NOT RUN | The smoke script extracts the archive into a temporary folder and uses only packaged files, but the local machine has the repository and toolchains installed. |
| Owner listening and game engine loop | NOT RUN | No listening test and no game engine loop of ten passes were run; examples were measured only. |
| Existing full CTest/VST3/desktop suites | NOT RUN locally | Local package build used `BUILD_TESTING=OFF`; CI runs the existing Linux, Windows, VST3 and desktop suites. |

## Reproduce

```powershell
# Windows x64, from an MSVC developer shell
cmake -S . -B .local/build/headless-package -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl `
  -DKJ_WARNINGS_AS_ERRORS=ON -DBUILD_TESTING=OFF -DKJ_STATIC_RUNTIME=ON
cmake --build .local/build/headless-package --target kj-headless kj-script
./tools/package-headless.ps1 -Headless .local/build/headless-package/bin/kj-headless.exe `
  -Script .local/build/headless-package/bin/kj-script.exe -Out .local/package -Platform windows-x64
./tools/test-headless-package.ps1 -Archive .local/package/kj-headless-0.1.0-alpha.6-windows-x64.zip
```

On Linux use GCC, `-Platform linux-x64`, no `.exe` suffix and the `.tar.gz` archive. [`GUIDE.md`](../engineering/headless-audio.md) contains the four example scripts and the exact commands run from the package root.
