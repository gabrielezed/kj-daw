# Windows live session verification

## Build identity

On 2026-12-02, the desktop identified itself as KJ `0.1.0-alpha.2`, Release, clean source `08850b167f2f6eaa08a5e507e3a894a1a9448f55`. Windows x64 build 26200, MSVC 19.44.35230, Windows SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4 and Ninja 1.13.2. The wire protocol, operation API and project format each remain version 1.

| Artifact | SHA-256 |
| --- | --- |
| `.local/build/desktop-live/kj-desktop_artefacts/Release/KJ.exe` | `dba5e702c957697cf48caf2a4e12ed8816148df690b9c3bdead4d1ba02091af0` |
| `.local/build/desktop-live/bin/kj-headless.exe` | `9b06321e1c2684d406f4819e5f4f3201dd99698ddc7bc0b7dc08a15c33317ea0` |
| Adjacent Evening Study demo, identical to the tracked fixture | `07f8b257abd1d13870913d36287524c33b10b74708ff87fb3f9ee7d57cb2167a` |
| WinLibs GCC 16.2.0 Release `.local/build/live-gcc/bin/kj-headless.exe` | `c5c46a6263d5c7d2869be6d0534f97712789c2d733adfa8cb5958e2a840fa292` |

Evidence and JUnit results are under `.local/reports/live-session-08850b1`. The two-process run is `run-137a350c465c4133bc6660332f773141`. Its `external-edit.png` SHA-256 is `281899dfcf8ae5e99535a11f699ecd627ac810e3bb8611785f2ec37d0facb9dd` and its saved fixture SHA-256 is `4aa72ca32e89555fcca0c32b5fea906042aebde6b8529bbcd6e21eca45e12dee`. The installed shortcut was read back separately and still targets the preserved [MIDI playtest build](windows-midi.md) at `48d1e32` with `--demo` and its recorded hash.

## Results

| Check | Status | Evidence |
| --- | --- | --- |
| MSVC Release and WinLibs GCC headless Release | PASS | MSVC CTest 7/7 and GCC CTest 5/5, including registry, transactions, persistence, offline audio, desktop parity and two-process workflow where available. |
| Independent client and live state | PASS | PowerShell discovered the desktop and an unsaved GUI edit. Track, clip and note pages and all 16 registry declarations matched. Preview kept revision and content. IPC changed pitch/velocity, removed/inserted a note and moved a clip. The GUI observed changes, rejected a stale drag and shared history in both directions. Save/reopen preserved the edit while rotating session identity even with reused entity IDs. |
| Admission, bounds and failure behavior | PASS | Queried the actual DACL and found only the current user SID. Covered missing, invalid, pending, read-only, expired, revoked and prior-session grants, stale bases, same-request replay, conflicting duplicate IDs, competing writes, invalid protocol/method/fields/ID, oversized frame, batch cap, partial disconnect, slow client, cancellation before dispatch and shutdown with queued work. Expiry uses the isolated fixture clock. |
| Desktop rendering and native baseline | PASS | Inspected the 1280×800 live workspace capture after the edit. The dedicated Win32 desktop reran the MIDI peer harness and inserted two notes at 96 DPI. The live workflow sends component events and uses scripted consent only in its synthetic fixture. |
| Hardware callback | PASS | USB Sound Device at 48 kHz, 480 samples. The same workspace used the live velocity change, went silent after removal and resumed after insertion while the hardware callback was active. The run covered seek and stop. Separate device smoke also exercised audition and pause. Both zeroed output after measuring samples. |
| Final candidate failures | PASS | No failed checks in the cited runs. Intermediate compile failures were corrected before the clean build. |
| Additional Windows verification | NOT RUN | Native interaction with the new consent dialog, multi-DPI pointer/focus and screen-reader testing, a separate machine connecting remotely, a second Windows account, deadline profiling, device switching and high-density live stress. Windows remote rejection is configured with `PIPE_REJECT_REMOTE_CLIENTS`. |
| Owner acceptance | BLOCKED | Requires the owner's MIDI playtest, original piano-roll report retest, and manual consent and live editing workflow. |

## Reproduce

From an x64 MSVC developer environment with CMake, Ninja and PowerShell 7:

```powershell
cmake --preset desktop-release -B .local/build/desktop-live
cmake --build .local/build/desktop-live --parallel 6
ctest --test-dir .local/build/desktop-live --output-on-failure
$exe = '.local/build/desktop-live/kj-desktop_artefacts/Release/KJ.exe'
$headless = '.local/build/desktop-live/bin/kj-headless.exe'
$reports = '.local/reports/live-session'
pwsh -NoProfile -File tools/test-live-session.ps1 -Executable $exe -Headless $headless -ReportDirectory $reports
pwsh -NoProfile -File tools/test-native-midi.ps1 -Executable $exe -ReportDirectory $reports
foreach ($mode in '--build-info','--capture','--verify-device') {
    Start-Process $exe -ArgumentList "$mode $reports" -Wait -PassThru -WindowStyle Hidden
}
```

For the WinLibs rerun, follow the [toolchain instructions](../agents/environment.md) and configure `cmake --preset release -B .local/build/live-gcc -DCMAKE_CXX_COMPILER=g++`, then build and use `ctest --test-dir .local/build/live-gcc --output-on-failure`. The verified Windows runs reused the pinned JUCE and Catch2 sources in `.local/build/desktop-msvc/_deps` through the corresponding `FETCHCONTENT_SOURCE_DIR` settings.

The test starts KJ and a separate PowerShell client against a synthetic project in a unique directory. It records protocol assertions, GUI component events, screenshots, saved files and hardware callback observations separately. Test builds enable the isolated verification mode. It uses a fresh fixture and a scripted consent decision. The normal application path requires a musician's decision. Hardware samples are measured before clearing output.

Use the [reference client walkthrough](../engineering/live-session.md) for a manual two-process run. Keep the owner MIDI acceptance and original piano-roll report in the [MIDI record](windows-midi.md).
