# ROUTE-001 Windows routing verification · 18 December 2026

[ADR-024](../decisions/0024-serial-routing.md) on codex/prepared-routing after [PR #12](https://github.com/gabrielezed/kj-daw/pull/12) at e98edc222419ca74e2900fe7be53a26c55c894d2. Windows x64, JUCE 8.0.13, Ninja Release with strict warnings and tests enabled. Clean 94a88b0b7f21aa9ded00a6f170d70ee6a3c50aed for audio, SDK and device results. Clean 8ae4335abcfa5e5fb364ade1cbf6e7c5a68794d8 changes two UI headers for long titles. Rebuilt and repeated MSVC CTest and captures there.

| SHA-256 | Local artifact |
| --- | --- |
| 5c1c716513928ae6ae7312d5b4ee4135fad5dc12c4d379b76ce8a9e36941a7a5 | MSVC 19.44 route-ms/bin/kj-headless.exe |
| 6b673b5a7536793c8006a82e07b57ef2654ab6ff9a8542194b0230ab9e9f1c30 | GCC 16.2 route-gcc/bin/kj-headless.exe |
| 4449dfef58e6306cd55667828306cfc81eca0b99b0c74b44c86930c81267cd51 | MSVC desktop 94a88b0 |
| 9d062084885a58ba470b3875acafe55810e910bed132ffcaaaff50162bf6428dd | MSVC provider test desktop 94a88b0 |
| 5cad6ed8e248b1cf34bd720becf1cbcae79ce0c9ede2630f506c15a30c672c5e | MSVC desktop 8ae4335 |
| 1deac33a585e823254b09ae4553ef022462578ca520a48bd65a7fd2a7e040180 | MSVC provider test desktop 8ae4335 |

## Results

- PASS MSVC 21/21, GCC 12/12 including source boundaries, provider-free core, audio, contract, recovery and headless workflows. [Independent formula checks](../../tests/unit/instruments.cpp) cover post-pan branching, summation, bypass, order, mute/solo, invalid edges, limits, missing slots, failed kernel admission and unchanged state. Compared 113-frame live kernel blocks with stereo production PCM. [Controlled ABI run](../../tests/vst3/verification.cpp) compared the attenuated native and VST3 group against the direct sum within 3 PCM counts. [Retained tests](../../tests/providers/processor_tests.cpp) include muted loop advancement through a group and independent tail reconstruction.
- PASS all seven [historical projects](../engineering/project-formats.md) against .local/reports/closure/golden, mono for 1–3 and stereo for 4–7. New WAVs under .local/reports/route-3455421f-b111-4741-9a49-564ba87150d1. SHA-256 by format below.
- PASS [synthetic generator](../../tests/fixtures/generate_routing.py) via preview, apply, inspect, two renders each. Concrete models six MIDI parts for drums, bass, guitars and vocal timing, SHA-256 a34725144a5d1583cac4e47465e8ba1c5620a404ca3f0e0522e97f10471bfdf8. Arc uses four electronic lanes, a sustained pad and repeated pattern, SHA-256 49df5def29da73265cad2ac00b8bf24ceefac54e55427f093201876256973041. No recorded tracks.
- PASS independent MCP [routing and rack](../../services/mcp/tests/channel_rack_workflow.py), retained, provider and VST3 workflows under .local/reports/route-sdk-final. Checked discovery 73/63/48, candidate isolation, commit, channel query and undo. Controlled VST3 gesture probe reported 40 releases and zero schedule replacements. External VST3 effects excluded.
- PASS silent [retained probe](../../tests/providers/desktop.cpp) under .local/reports/route-retained-341c33b3266044dda3a4c01dae287c36. One USB endpoint at 48 kHz, stereo, 480 frames. Pan update 14 µs. Routing and group level preserved schedule. Group peak L 0.105249 R 0.0751781. Across the mixed run including direct and routed phases, 1,332 kernel observations, p50 8 µs, p99 13 µs, maximum 20 µs, none over 10 ms. Four instances created and destroyed. This excludes OS scheduling and hardware buffering.
- PASS [desktop exercises](../../tests/desktop/WorkspaceVerification.cpp) for Ctrl+M, selection, fader keyboard step, destination, insert order, bypass, Escape cancellation, undo, rejected group deletion, scrolling and routed device restart on the available endpoint. Captured 24 synthetic JUCE renders at 1280×800 and 1920×1080 with empty/populated sessions, both themes, scales 100/150/200%, plus long-name overflow. Spot-reviewed the standard light and dark views and overflow. At 94a88b0 long labels shrank excessively. At 8ae4335 the strip abbreviates with the full title retained. Local directory .local/screenshots/route-da7b198d-b7ea-44ae-824f-558f3b8e6133. Light 1280 SHA-256 1f36c53687c8efaaf93ad45c0210ce33574b13cd49020cfe255a58d408e51a95, dark 1920 d5cd4283f4a5fa374bde41f91e639d1ad35ab5db0bb9cd6963f534f5af2482cd.
- FAIL during development, corrected. An initial ordering example was below clipping. Increased fixture gain and checked both orders against independent formulas. The first generator used clip length as source ID. It now reads the source field from preview records.
- NOT RUN native DPI changes, physical keyboard and assistive technology, comprehensive focus traversal, listening, physical underrun counts, allocation instrumentation, broad plugin compatibility and endurance. Owner acceptance remains open. Effects are memoryless. Route changes can step at block boundaries.

~~~text
1 705554914f88276f39901e48568d183eaff86f236cb491c2286e29a588296957
2 e8bcb57a5327eaa1e43a96d475169749f4fb62f937633809057807257079efa5
3 af7746f8a453e85ec2e5d17d38de8347e6b729abcc4ddadb19b3e6098ae548a7
4 96ac0c94d5a445d933f646519b033d2e8117a02d727e89f31389e9732b989c0f
5 96ac0c94d5a445d933f646519b033d2e8117a02d727e89f31389e9732b989c0f
6 c62441d5679c0a3cb3ce1eef481b742e087da67dd8ae420b208e5f2873886109
7 f1839dd9ec2a2dadff457d945ca37c411fece93dc1364f6eaf543bb6b8c41a94
~~~

## Reproduction

Use the [local toolchains](../agents/environment.md) in separate shells. Set FETCHCONTENT_SOURCE_DIR_CATCH2 and FETCHCONTENT_SOURCE_DIR_JUCE to cached copies under .local/build/desktop-msvc/_deps when available. Choose fresh report paths.

~~~powershell
cmake --preset desktop-release -B .local/build/route-ms -DCMAKE_CXX_COMPILER=cl
cmake --preset release -B .local/build/route-gcc -DCMAKE_CXX_COMPILER=c++
foreach ($build in 'route-ms','route-gcc') {
    cmake --build ".local/build/$build" --parallel 3
    ctest --test-dir ".local/build/$build" --parallel 3 --output-on-failure --output-junit route.xml
}
$d = '.local/build/route-ms'
$exe = "$d/kj-desktop_artefacts/Release/KJ.exe"
$provider = "$d/kj-provider-test-desktop_artefacts/Release/KJ Provider Verification.exe"
$fixture = "$d/kj-vst3-abi-fixture_artefacts/Release/VST3/KJ ABI Instrument.vst3"
$out = ".local/reports/route-" + [guid]::NewGuid()
python tests/fixtures/generate_routing.py "$d/bin/kj-headless.exe" "$out/songs"
& $exe --capture "$out/captures"
& $provider --verify-retained "$out/probe"
$env:PYTHONPATH = "$PWD/services/mcp"
$py = '.local/mcp-venv/Scripts/python.exe'
& $py services/mcp/tests/channel_rack_workflow.py --desktop $exe --reports "$out/rack"
& $py services/mcp/tests/vst3_workflow.py --desktop $exe --fixture $fixture --reports "$out/vst3"
& $py services/mcp/tests/provider_workflow.py --desktop $provider --reports "$out/provider"
& $py services/mcp/tests/retained_workflow.py --desktop $provider --reports "$out/retained"
~~~

## Group-only close regression

FAIL on 4f7f8e1 with a local desktop regression probe. After gain and insert saves, undo, redo and reopen, bypassing only a group slot allowed the close continuation to run immediately. The [saved snapshot comparison](../../modules/ui/core/WorkspaceState.hpp) omitted groups. Archived pre-probe executable at .local/reports/KJ-5cad6ed8-before-bus.exe.

PASS on clean 231b8c7b75c3106fa902e002216c75d93f090bcb, existing MSVC 19.44 x64 Release tree. SHA-256 f6babcfd79a57f0e1a0f6a1bd813915d9c2a40705bbb5192e8f3e9fa053e3e17 for .local/build/route-ms/kj-desktop_artefacts/Release/KJ.exe. Run `cmake --build .local/build/route-ms --parallel 3` and `ctest --test-dir .local/build/route-ms --parallel 3 --output-on-failure --output-junit bus.xml` in the developer shell. All 21 passed. The [production desktop workflow](../../tests/desktop/WorkspaceVerification.cpp) checks unsaved gain and insert addition, clean saves, dirty undo, clean redo, reopen equality, immediate clean close and deferred close on bypass. NOT RUN physical dialog button interaction or owner acceptance.
