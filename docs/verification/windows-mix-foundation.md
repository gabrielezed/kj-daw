# MIX-002 Windows foundation, December 19, 2026

## Source and artifacts

Main advanced by 14 commits from 0b8a58a to e76c0cc38ed033eb5be71890da3372f1bc02939f. No local-only branch commits. PRs #13, #14 and #16 entered main, #15 entered the workspace branch and #17 entered the continuation leading to #16. PR #18 holds historical documentation corrections. The second Claude worktree remained at 6d4c61f. No owner files, caches or branches were retired.

MSVC 19.44.35230, x64, Windows SDK 10.0.26100.0, CMake 4.4.4, JUCE 8.0.13 and Catch2 3.8.1. Used existing dependency sources after a certificate failure fetching Catch2. Production builds used separate clean worktrees under `.local/worktrees` to preserve the original checkout and identify the executable. Retain them for review until the builds are archived.

| Revision and artifact | SHA-256 |
| --- | --- |
| e76c0cc [CI package](https://github.com/gabrielezed/kj-daw/actions/runs/50484012597), matched revision and bundled checksum | A85274EE4776E79A68696D8122BD4178ADB292E8157B98FCBD9EEBA1E871BBFD |
| e76c0cc clean local production, mix-baseline | 0D89A1FE74C9013A9C549C097234CE7EBA86B2FA8AABE5CDC29731DF9F3FDEE3 |
| e76c0cc verification, retained as .local/mix-baseline.exe | C32A1350BBB9A2E2720731075EE49C312BC03070BAF5E771153944FCCE422407 |
| 9f700517fbdaa8b67c381dfa04a893c883cd993f verification, mix-ms | 8BE694198BDBD3C61B2DA1400C0F93A000AF5389C1A6031F7790710BD9480398 |
| 9f700517fbdaa8b67c381dfa04a893c883cd993f clean production, .local/deliver/MIX-002-9f70051/KJ.exe | 21A258740D1C4A674DC68FF45A540F5AC098DD0588D4E08ED47ACC162C28F7B3 |

All 13 accompanying project and media files matched CI byte for byte. Executables differ (local Ninja vs CI Visual Studio). Reproducible PE output was not established. Verification builds include extra entry points. The main checkout contained two unrelated untracked items. The baseline verification header reported dirty and the final MSBuild verification header reported unknown. Git HEAD and build logs identify those test runs. Both production headers reported their exact commits and clean state.

## Reproduction

Run in an MSVC developer shell. For local dependency reuse append `-DFETCHCONTENT_SOURCE_DIR_JUCE=<juce-src> -DFETCHCONTENT_SOURCE_DIR_CATCH2=<catch2-src>` from the retained desktop-msvc dependency tree.

```powershell
cmake -S . -B .local/build/mix-ms -G "Visual Studio 17 2022" -A x64 -DKJ_WARNINGS_AS_ERRORS=ON -DKJ_BUILD_DESKTOP=ON
cmake --build .local/build/mix-ms --config Release --parallel 4
ctest --test-dir .local/build/mix-ms -C Release --output-on-failure
cmake -S . -B .local/build/mix-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=cl -DCMAKE_C_COMPILER=cl -DKJ_WARNINGS_AS_ERRORS=ON -DKJ_BUILD_DESKTOP=ON -DBUILD_TESTING=OFF
cmake --build .local/build/mix-release --target kj-desktop -j 6
pwsh -File tools/check-docs.ps1
```

- PASS both verification builds, 22/22 CTests each. Includes core, provider isolation, owner shutdown, recovery, region split/trim/move and format round-trip, routing, desktop, live, long export and controlled VST3. Existing desktop shadow warnings remain. See [desktop assertions](../../tests/desktop/WorkspaceVerification.cpp) for Ctrl+M, Producer, Sound Engineer, cursor zoom and FX peer taskbar flags.
- PASS `kj-headless discover-routing` API 1, 84 commands. Both independent MCP runs used the [CI commands](../../.github/workflows/ci.yml) from services/mcp with the locked environment and mix-ms Release paths. Seven unit tests, conformance and all nine workflows passed, including candidate production, shared undo, external VST3, provider, assets and pattern parity. Local logs under .local/mix-mcp*.log. The final controlled instrument run measured 507 callbacks, p99 90 microseconds, maximum 406, zero above nominal deadline at 48 kHz / 480 frames. This does not establish hardware underrun freedom.
- PASS `kj-headless render` on [formats 1 through 7](../engineering/project-formats.md), mono for 1–3 and `--stereo` for 4–7. All seven SHA-256 values matched .local/reports/closure/golden. See .local/mix-parity.log.
- FAIL before fix, 12 failed assertions in [master-only regression](../../tests/unit/effects.cpp) on integrated logic. PASS after fix, including creation, removal, move, bypass, parameter and checkpoint commands, undo and redo. Desktop dispatch verified the title marker and cancellation at the common save prompt for New, Open and Close. A simulated pending checkpoint reached New before the dirty decision. Existing group guard passed. No project schema or command change.
- PASS isolated cold scan and cache reload using the library scanner with a single selected module. Controlled dry/default/edited PCM16 peaks 3284/1642/821. Installed FabFilter One via `--verify-external-vst3` reopened and exported 269000 frames with peaks 6803 on both channels. The [probe](../../tests/vst3/verification.cpp) uses isolated data. No vendor files are distributed.

## Commercial effect

Update December 19, 2026: the [determinism probe](mix-002-compensation.md#pro-r-2-determinism-result-december-19-2026) shows that fresh Pro-R 2 instances differ from each other at a fixed block size, so the variability below is internal to the plug-in.

Ran `KJ.exe --verify-external-effect "<installed Pro-R 2 module>" "<disposable directory>"` three times with the verification binary. Default state, stereo one-second audio region, 100 ms decaying hit, 48 kHz. PASS measurable effect. First live-mode graph left input and output peaks 0.4777832 and 0.4482498, post-hit peak 0.0437639. Bypassed PCM tail zero. Wet render and streamed stereo WAV both reached 288000 frames with first-run tail peaks 1437 and 1581 respectively.

FAIL exact wet render/export equality. Maximum PCM16 differences 407, 422 and 378. Repeated dry and wet retained renders matched their respective first runs. Streamed exports differed from the first by up to 486 and 386. Live tails varied too. Cause unassigned. Compare fresh instances at fixed order and vary block partition independently before attributing this to the sink. The earlier inaudible reverb was not reproduced. The separate owner report that effects work does not resolve it.

## Boundaries

NOT RUN physical listening, original long-decay settings, real desktop cold start across all installed folders, native dialog interaction, mixed DPI, Alt+Tab, full automatic project restart, and physical UI timing field inspection. No owner acceptance inferred. The commercial live probe called the live-mode mixer directly, without physical output.

BLOCKED on [contract review](../decisions/0031-serial-compensation-proposal.md) for compensated playback and safe retained DSP reset. NOT RUN compensated impulse/null, seek/loop/reset, timing change and cascaded-tail gates. Current effects still use the longest single reported tail capped at ten seconds. Cascades can truncate. Prepared timing in the FX window is an activation snapshot only.
