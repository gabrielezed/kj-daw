# Headless overwrite protection and guide verification

#338 step 2 stage 1 (#350), branch `deepseek/headless-002-overwrite` from `c28dd2a2`, built before the stage commit (dirty working tree). Local environment: Windows 11 Pro, CMake 4.4.4 (Kitware), Ninja 1.13.2, MSVC 19.44.35230.0, Release with `KJ_WARNINGS_AS_ERRORS=ON`. Linux x64 was not built locally; Linux checks rely on the PR `headless-package` CI job and the symbol measurement below.

## Checks

| Check | Result | Observation |
| --- | --- | --- |
| Desktop Release configure and build | PASS | `cmake --preset desktop-release` with the MSVC x64 dev shell, then targets `kj-headless`, `kj-tests` and `kj-storage-faults` with `--parallel 5`. |
| Shared save refusal unit tests | PASS | New `tests/unit/output_overwrite.cpp` `[overwrite]` filter: 5 cases, 30 assertions. Covers byte-for-byte refusal, `conflict` code, direct `ProjectStorage::save(..., ExistingFile::refuse)`, older-format refusal even when replacing, atomic no-replace publication, a target appearing after the storage object opened, and a 4-thread first-save race with one winner and no leftover recovery journal. |
| New headless overwrite workflow | PASS | `ctest --preset desktop-release -R 'headless-overwrite|storage-process-recovery'`: `headless-overwrite` PASS. `tests/integration/headless-overwrite.cmake` checks `new`, `apply`, `import-midi`, `script` and `plan` refuse existing outputs with `conflict`, leave old bytes unchanged, preserve old bytes after failed writes even with `--overwrite`, allow deliberate replacement with `--overwrite`, and keep older formats refused with `version`. |
| Existing recovery and headless workflows | PASS | `storage-process-recovery` PASS after updating intentional overwrites in `storage-recovery.ps1` with `--overwrite`; `headless-workflow` PASS after updating its legacy-format `new` case to `--overwrite`. |
| Full desktop-release CTest | FAIL (55 passed, 5 failed, 1 skipped; all stage 1 tests pass) | After `cmake --build --preset desktop-release --parallel 4` built every target, `ctest --preset desktop-release --parallel 4 --output-on-failure` failed 5 of 61: `vst3-folders-workflow` and `vst3-editor-isolation` ran concurrently with other VST3 suites. Serial reruns then gave `vst3-folders-workflow` PASS, `vst3-editor-isolation` FAIL (`outsider did not get the foreground`), `production-desktop-workflow` FAIL (`Three groups do not fit in the mixer`), `history-faults` FAIL for two cases (`A part of the version history is damaged and cannot be opened: bbe9f6f7`, reproduced identically with the four changed persistence/platform files reverted to `HEAD`), and `scripting` timeout isolated to `The sandbox leaves only memory and the two pipes` (the other 41 scripting cases pass individually). `held-keys-desktop-workflow` is skipped by the suite. |
| Windows package build and clean extraction | PASS | `KJ_STATIC_RUNTIME=ON`; archive `kj-headless-0.1.0-alpha.6-windows-x64.zip` SHA-256 `dd7ce2468dd2331f1b6aad74125b19741c24f0c5f4af7923d1dc353db9e4e611`. `tools/test-headless-package.ps1` PASS: checksums, notices, version, refusal check, four examples run twice with identical hashes, `out/layers` and `out/layers 2` identical. |
| Guide blocks twice from package | PASS | Extracted archive; all actual `GUIDE.md` PowerShell blocks ran in sequence twice under Windows PowerShell 5.1: pass 1 exit 0, pass 2 exit 0. Hashes matched between passes and step 1 for `impact-1.wav` (`74d0637d...d51c36`), `loop.wav` (`421ed81a...5af9a19`) and the interface outputs; layered folder pass 2 landed in `out/layers 2` with identical file hashes. |
| Linux package glibc requirement | PASS (measured from ELF symbols) | Step-1 Linux artifact `kj-headless-0.1.0-alpha.6-linux-x64.tar.gz` (SHA-256 `01be529a2cc24a0eaad2e6c251bb18dc573ae584a2cc53f1635e212ec6847dcb`) has max symbol `GLIBC_2.38` for both `kj-headless` and `kj-script`; package script writes `glibc: 2.38 or newer` to `VERSION.txt` on Linux, test recomputes it with `readelf` and checks `GUIDE.md`/`SKILL.md`, both state glibc 2.38. PR CI will verify the new Linux package. |
| Linux package build and test | NOT RUN locally | No local Linux/WSL build; PR `headless-package` CI builds and runs `tools/test-headless-package.ps1`. |
| PR CI (run 53334561406) | PASS | All jobs succeeded on `43c374a7`: `worker`, `linux (release)`, `linux (asan-ubsan)`, `tsan`, `windows (core)`, `windows (desktop)`, `windows (vst3-editor)`, `windows (vst3-isolation)`, `windows-package`, and both `headless-package` jobs (Linux glibc 2.38 test and Windows package test). |
| ASan/UBSan and Linux full CTest | NOT RUN locally | WSL is unavailable on this machine; PR CI runs Linux and sanitizer presets. |
| Older build image (for lower glibc) | NOT RUN | CI build image unchanged; evaluation of an older Ubuntu image was left out because it changes release packaging policy and was optional. |
| Owner listening and clean-machine acceptance | NOT RUN | No listening or clean-machine runs; measurements and packaged commands only. |

## Reproduce

```powershell
# MSVC x64 developer shell in the worktree
cmake --preset desktop-release
cmake --build --preset desktop-release --target kj-headless kj-tests kj-storage-faults --parallel 5
ctest --preset desktop-release -R 'headless-overwrite|storage-process-recovery|headless-workflow' --output-on-failure

# Windows package
cmake -S . -B .local/build/headless-package -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl -DKJ_WARNINGS_AS_ERRORS=ON -DBUILD_TESTING=OFF -DKJ_STATIC_RUNTIME=ON
cmake --build .local/build/headless-package --target kj-headless kj-script --parallel 5
pwsh -File tools/package-headless.ps1 -Headless .local/build/headless-package/bin/kj-headless.exe `
  -Script .local/build/headless-package/bin/kj-script.exe -Out .local/package -Platform windows-x64
pwsh -File tools/test-headless-package.ps1 -Archive .local/package/kj-headless-0.1.0-alpha.6-windows-x64.zip
```

The guide still means measured output, not listening: `docs/verification/headless-package.md` keeps the owner listening and game-engine loop checks open.
