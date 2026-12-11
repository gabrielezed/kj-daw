# Windows Channel Rack verification

The [PATTERN-002 draft](https://github.com/gabrielezed/kj-daw/pull/9) starts at integrated main 7cb153cb340bbafcd8d89de4bb65d2b3877ed04f. The candidate was built from clean source 66c8cc9d5c428000791f09ffbfc1f8f6550b9399. Product version is 0.1.0-alpha.6, project format 7, operation API 1. Windows x64 build 26200 used MSVC 19.44.35230 Release, Windows SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4 and Ninja. Headless Debug used GCC 16.2.0.

| Artifact | SHA-256 |
| --- | --- |
| MSVC Release KJ.exe | 095e712a209069cd8f4db16c8fb6bc2e6f9b98b7a7ccb3a23789401740720ecc |
| MSVC Release kj-headless.exe | 5d7f99e358ae4006ff378eb361fb228517c5dddc3c70b1d737110be1197fbe5e |
| GCC Debug kj-headless.exe | d1a48be4a7da02e387005c34045a4686d645d2ea39181062a25fff82222f9695 |
| Yard Signal project | cf5d14b1240bd683d83fe206639e9ee5b59204bcfb9b92b388104510f702188f |
| Yard Signal stereo WAV, 48 kHz | f1839dd9ec2a2dadff457d945ca37c411fece93dc1364f6eaf543bb6b8c41a94 |

| Gate | Result | Observation |
| --- | --- | --- |
| Headless and desktop suites | PASS | 10/10 GCC Debug, 17/17 MSVC Release. The checks include dependency enforcement, provider-free core, third provider, descriptor-driven resource binding, exact tempo oracle and process recovery. |
| Format 1–6 migration | PASS | Migrated separate copies to format 7. Original file hashes held. WAV files matched the MSVC alpha.5 renderer bit for bit, using historical mono for 1–3 and production stereo for 4–6. After Hours kept its asset relationships. |
| Format 7 and recovery | PASS | Atomic rollback and allocator preservation, duplicate and dangling identity rejection, same-source aliases inside variations, dirty state, sample-preserving Save As, reopen and process termination during a pattern save. Recovered records differed only in the intended pattern rename. |
| Blank-project component workflow | PASS | Started with an empty workspace, admitted disposable media, edited over the rack and Piano Roll, painted and erased as one undo step each, rejected stale and cancelled gestures, edited grouped velocity, protected off-grid material, switched to a triplet grid, arranged eight occurrences and made the last independent. The same paint produced identical API and desktop snapshots. Save/reopen and stereo export succeeded. |
| Native input and layout | PASS | Win32 messages through a dedicated JUCE peer inserted a canonical step at 96 DPI. Light 1280 × 800 and compact dark 850 × 600 captures were inspected. The dark capture used 150% image scale. |
| Independent MCP and direct IPC | PASS | The SDK verified 63 operations, paged lane/track/source identities, edited an open desktop in both directions, rejected read-only and stale writes, rejected legacy incomplete clip traversal, and exercised scoped looping. Candidate and committed audio matched. The first occurrence stayed identical when only the eighth was made unique, and undo/redo restored the measured results. Earlier live session, transport, timing, single-source pattern, stereo production, assets, third-provider, adapter conformance and render/analysis checks also passed. |
| Actual device callback | PASS | On USB audio at 48 kHz with 480-frame blocks, the silent hardware probe looped sampler and synth voices with concurrent offline rendering and ten live MIDI edits. It resumed arrangement playback after preview. See measurements below. |
| Owner production, interactive local file picker, and musical listening | NOT RUN | Use the [blank-project walkthrough](../engineering/channel-rack.md#desktop-walkthrough). Technical audio output does not establish musical acceptance. |
| Configured Codex host consent, device endurance and underruns | NOT RUN | Scoped tests used a separate SDK process and isolated approval. The callback probe is short and does not measure device underruns. |
| Native multi-DPI, screen reader and physical durability | NOT RUN | One native DPI, component rendering and Windows process interruption were exercised. |

## Measured output

The arrangement prepared 263 sounding occurrences with a maximum of six concurrent voices and 55,200 decoded sample bytes. One preparation took 111 µs. Loop handoff took 24 µs and ten edit handoffs took 481 µs total. The callback sampled 215 blocks with p50 16 µs, p99 35 µs, max 41 µs and zero nominal deadline misses.

Yard Signal contains seven linked Main Signal occurrences, an independent Turnaround and four linked Answer occurrences. The stereo output has 1,224,157 frames (25.503 seconds at 48 kHz), peak 0.173 left and 0.192 right, and zero pre-clamp overranges.

## Reproduce

The retained executables are under .local/build/channel-rack-desktop and .local/build/channel-rack-debug. Evidence under .local/reports/channel-rack/final includes build identity, hashes, CTest JUnit output, component captures, native input, candidate measurements and the golden migration comparison.

```powershell
cmake --preset desktop-release -B .local/build/channel-rack-desktop
cmake --build .local/build/channel-rack-desktop --parallel 5
ctest --test-dir .local/build/channel-rack-desktop --output-on-failure
cmake --preset debug -B .local/build/channel-rack-debug -DCMAKE_CXX_COMPILER=c++
cmake --build .local/build/channel-rack-debug --parallel 5
ctest --test-dir .local/build/channel-rack-debug --output-on-failure
./tools/check-docs.ps1
$desktop = '.local/build/channel-rack-desktop/kj-desktop_artefacts/Release/KJ.exe'
$headless = '.local/build/channel-rack-desktop/bin/kj-headless.exe'
$report = '.local/reports/channel-rack/repeat'
./tools/build-evidence.ps1 -Configuration 'MSVC Release' -Artifact @($headless, $desktop) -Output "$report/build-release.json"
./tools/test-native-midi.ps1 -Executable $desktop -ReportDirectory "$report/native"
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/channel_rack_workflow.py --desktop $desktop --reports $report
& $headless render tests/fixtures/yard-signal/yard-signal.kj "$report/Yard Signal.wav" --stereo
```

The 120-second full-render limit, mono sampler output, linear interpolation quality, approved remote external-file import, and the RT-001 endurance and physical durability gates remain tracked. EXPORT-001 covers bounded production export for longer songs. See the [Channel Rack walkthrough](../engineering/channel-rack.md) and [backlog](../roadmap/backlog.md).
