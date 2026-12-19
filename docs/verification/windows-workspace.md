# UX-001 Windows workspace · 18 December 2026

[Main CI](https://github.com/gabrielezed/kj-daw/actions/runs/50276276234) passed at 0ca9d30. Clean 3be354594b86a3cf0cf55f9493479679d54cde91 added only a [fixture option](../../tests/fixtures/generate_routing.py) and [capture path](../../tests/desktop/WorkspaceVerification.cpp). Clean 312dd7b366232de8169bafc34a943d5ebf16307d supplied both final executables. Windows x64 build 26200, MSVC 19.44, JUCE 8.0.13, Ninja Release, CMake 4.4.4. Local evidence .local/reports/ux-312dd7b.json.

| Tree under .local/build | SHA-256 of kj-desktop_artefacts/Release/KJ.exe |
| --- | --- |
| ux-production, BUILD_TESTING OFF | c51a1105a18623a289a1aff6ec57ede9afa20d2344e37bba2e527d6635c61eaf |
| route-ms, BUILD_TESTING ON | 125c32bbdca5b3330f66d4081656b8a40856b5f73e1e52291b1f3a4a9864ff0d |

## Matched review

Local .local/screenshots/ux02 contains sessions, before, after, confronto.html and sha256.txt. PASS 60 pairs at 1280×800 and 1920×1080 with light and dark themes at 100%, 150% and 200% JUCE image scale. Checked dimensions and hashes for all. Visually sampled all five views, including light widescreen and dark compact. Same projects, stopped transport, selection and logical bounds per pair. Dark 1280 mixer at 100% changed from 227b61bd41cd93709f773a37364eeb891523c588cfe15f6fbeb07bec140743b9 to d33b9ad85ef33738f914cd595f564032ae11d586f8ac139e4d02d9601fed5e93.

| Logical pixels or complete items | 1280 before | 1280 after | 1920 before | 1920 after |
| --- | ---: | ---: | ---: | ---: |
| Lane area / complete 48 px rows, no target | 287 / 5 | 623 / 12 | 567 / 11 | 903 / 18 |
| Mixer height | 205 | 695 | 205 | 975 |
| Track width | 145 | 98 | 145 | 99 |
| Complete tracks plus bus and master | 4 + 2 | 8 + 2 | 8 + 2 | 14 + 2 |

Computed from [component bounds](../../modules/ui/workspace/Workspace.cpp) and [strip allocation](../../modules/ui/workspace/Mixer.hpp) at scroll origin. A row missing even one pixel is excluded. Production recovers 330 px and the 6 px divider. Mixing replaces the arrangement. At 1280 the inspector is 300 px, slot buttons 30 px tall, mute and solo 43 × 26 px, zoom buttons 27 × 26 px. Long names abbreviate with full strip titles. The first pass cut off a strip and showed broken glyphs. Rechecked whole banks and plain-text destinations. Scale labels remain small. No compact mixer or separate recording layout.

Concrete36 uses 36 generated MIDI tracks, two groups and native inserts. Arc uses four pattern lanes and four placements. The empty project has no editor allocation. Two independent CLI renders matched per project including Concrete and Arc. Concrete36 WAV SHA-256 64cb89829503d42ed91c7b20b92ac75abdc29f5b818e91545b067c4668091931.

## Regression and reproduction

- PASS 21/21 CTest including provider boundaries, API, audio, storage, live desktop, save/reopen, routing and insert history. Production workflow retained revision, project, clip and running transport through two switches, observed the hard-left meter and restored redo after switching.
- PASS Win32 messages on an isolated desktop at 96 DPI with tab changes, instrument browser, note and step insertion, asset selection and export cancellation. This used the verification executable.
- PASS five independent MCP workflows under .local/reports/ux-sdk-312dd7b covering production, Channel Rack and routing, controlled VST3, provider and retained processor. The editor stayed open through Mixing and candidate rendering. 40 releases and zero schedule replacements in the controlled gesture probe.
- NOT RUN physical keyboard and pointer, screen reader, physical multi-monitor DPI, broad plugin matrix, owner listening and visual acceptance. No claim of callback endurance. Production binary built separately without verification entry points.

Use the [developer shell](../agents/environment.md) and [routing SDK commands](windows-routing.md#reproduction). Build both revisions separately. Generate fixtures once. Keep the sessions directory beside both output folders.

~~~powershell
cmake --preset desktop-release -B .local/build/route-ms -DCMAKE_CXX_COMPILER=cl
cmake --build .local/build/route-ms --parallel 3
$d = ".local/build/route-ms"
$exe = "$d/kj-desktop_artefacts/Release/KJ.exe"
$root = ".local/screenshots/ux-" + [guid]::NewGuid()
python tests/fixtures/generate_routing.py "$d/bin/kj-headless.exe" "$root/sessions" --dense
Start-Process $exe -WindowStyle Hidden -ArgumentList "--capture $root/before" -Wait
# Rebuild at 312dd7b before continuing.
Start-Process $exe -WindowStyle Hidden -ArgumentList "--capture $root/after" -Wait
ctest --test-dir $d --parallel 3 --output-on-failure --output-junit after.xml
pwsh -File tools/test-native-midi.ps1 -Executable $exe -ReportDirectory "$root/native"
$env:PYTHONPATH = "$PWD/services/mcp"
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/production_workflow.py --desktop $exe --headless "$d/bin/kj-headless.exe" --reports "$root/production"
cmake --preset desktop-release -B .local/build/ux-production -DCMAKE_CXX_COMPILER=cl -DBUILD_TESTING=OFF
cmake --build .local/build/ux-production --target kj-desktop --parallel 3
~~~

## Named tracks and WAV follow-up

Clean ed4982cfcb62d05188581135c9f8542686c5e61c, Windows x64 Release, MSVC 19.44, JUCE 8.0.13. This supersedes the earlier candidate for review.

| Local build under .local/build | KJ.exe SHA-256 |
| --- | --- |
| ux-lanes-production, desktop-release with BUILD_TESTING=OFF | `6A920C4E4DC24A3D1402BE6CC917A335B429AAA9A6145CA2F7B5D2715164AAF0` |
| route-ms, verification | `55376A2005FC0476C4700A9FD4B4F5E58CD1C178E85D068EF244E97A2BCCA89F` |

- PASS `cmake --build .local/build/route-ms --parallel 4` and `ctest --test-dir .local/build/route-ms --parallel 3 --output-on-failure`, 21/21. Includes desktop naming, children, drop handler and history, migration and stereo timing.
- FAIL first concurrent GCC run, 11/12. The recovery child missed its checkpoint timeout. PASS isolated Release rerun `ctest --test-dir .local/build/route-gcc --parallel 1 --output-on-failure`, 12/12.
- PASS `pwsh -File tools/test-native-midi.ps1 -Executable .local/build/route-ms/kj-desktop_artefacts/Release/KJ.exe -ReportDirectory .local/reports/ux03-native-final`. Win32 messages at 96 DPI include export cancellation at 850 × 600.
- PASS against route-ms using `services/mcp/tests/channel_rack_workflow.py`, `vst3_workflow.py` with the ABI fixture and `production_workflow.py` with the matching headless build. Includes remote child placement, routing read and undo.
- PASS verification executable `--capture .local/screenshots/ux03` with disposable layers.kj. Inspect tracks.png and floating.png.
- NOT RUN physical Explorer drop, mixed monitor scaling, screen reader and owner listening. [Audio limits](../engineering/audio-assets.md) apply.

## Inline BPM and full-song import

Windows x64 Release, MSVC 19.44, JUCE 8.0.13. Clean revision 62f61fff154a1bbc5fe8c14f271b96341ed18e7e supersedes ed4982c for review.

| Local build under .local/build | KJ.exe SHA-256 |
| --- | --- |
| ux-audio-production, desktop-release with BUILD_TESTING=OFF | `654630bbaed98b896fa0c59f1ec05a6cd086a005d56aef83cef2e1f57a71cac9` |
| route-ms, verification | `ffa875a22366839dc4f19b6f2bf98e70879ee82430940d3f38f115d8843bc738` |

- PASS `cmake --build .local/build/route-ms --parallel 3` and `ctest --test-dir .local/build/route-ms --parallel 2 --output-on-failure`, 21/21. Includes a component double-click at the second tempo point, decimal comma, timer refresh, undo and cancellation. An earlier build failed calling a protected JUCE override in the test. The regression now uses public component dispatch.
- PASS GCC Release core at 6488fb8, 12/12 with `ctest --test-dir .local/build/route-gcc --parallel 1 --output-on-failure`. The follow-up only changes the desktop test.
- PASS `pwsh -File tools/test-native-midi.ps1 -Executable .local/build/route-ms/kj-desktop_artefacts/Release/KJ.exe -ReportDirectory .local/reports/audio-inline-native` at 96 DPI, including overwrite cancellation.
- PASS `KJ.exe --verify-assets-ui ROOT` on the verification build. Generate a 440 Hz stereo sine at 48 kHz under ROOT/codec-fixtures with FFmpeg. Use 180 s PCM16 long.wav and one second each of float.wav (pcm_f32le), tone.flac, tone.ogg (Vorbis), tone.mp3 and tone.aiff. The handler admitted six tracks, undid and redid the batch, saved and reopened. The initial early-bin assertion failed on MP3. The one-second MP3 decoded to 49,536 frames including delay and padding. The final signal assertion samples the middle of every file. No gapless claim.
- PASS `kj-headless render asset-workspace.kj full.wav --stereo --rate 48000 --report` on the reopened project. The 34,560,078-byte input yielded 8,640,000 stereo frames. FFmpeg volumedetect over the final two seconds measured a peak of -21.1 dB. The retained analysis duration policy is independent of import and streamed export.
- NOT RUN physical Explorer gesture, high-DPI hardware or owner listening. Review [memory, conversion and restoration](../engineering/audio-assets.md) before distributing projects to older clients.

## Dark startup and track nesting

Windows x64 Release, MSVC 19.44, JUCE 8.0.13. Source 9f5f906a46d01c48506c0ebdf10ee2fa455fe469 plus the MCP test correction committed with this record. The correction sends and expects the root parent as the canonical string ID `"0"`.

| Local build under .local/build | KJ.exe SHA-256 |
| --- | --- |
| ux-tree-production, desktop-release with BUILD_TESTING=OFF | `303144edde11ab2efe01de1262b956839d1cbe7472339ee9eb26eef3e832dbea` |
| route-ms, verification | `7b7aa1667dbfb2e12c06d915320c635d78d06e040f494aa3377d3de603d84f0b` |

- PASS `cmake --build .local/build/route-ms --parallel 4` and `ctest --test-dir .local/build/route-ms --parallel 2 --output-on-failure`, 21/21. The desktop check asserts a dark start with Rack and Patterns closed, legacy settings with `dark=false`, `rackVisible` and the pattern browser that still open closed and dark, an explicit light choice that survives restart, pattern tools closing on project replacement, header-drag nesting, a rejected drop into a descendant, unnesting that keeps the subtree together, and undo.
- PASS GCC Release core, 12/12 with `ctest --test-dir .local/build/route-gcc --parallel 1 --output-on-failure`. Unit coverage includes subtree moves in both directions, cycles, the eight-level limit, undo, redo and save round trip.
- PASS `services/mcp/tests/channel_rack_workflow.py` against route-ms, including remote `tracks.set-parent` to the root and undo.
- FAIL Windows CI MCP step since ed4982c: `pattern_workflow.py` added `"MIDI 1"` while the GUI now names new tracks `"Track 1"`, so the byte-parity check differed in one track name. The external composition now uses `"Track 1"`. PASS locally every MCP workflow of the CI step against route-ms, including pattern IPC and MCP byte parity.
- PASS `KJ.exe --capture` on the verification build. empty-dark-1280x800.png shows the dark arrangement with no drop prompt and closed pattern tools.
- NOT RUN physical mouse drag, high-DPI hardware and owner acceptance.
