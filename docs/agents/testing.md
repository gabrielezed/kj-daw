# Verification levels

| Tier | Scope | Baseline command or gate |
| --- | --- | --- |
| 1 | Strict build, unit invariants, time arithmetic, docs | `cmake --build --preset debug`, `ctest --preset debug -L unit`, `pwsh -File tools/check-docs.ps1` |
| 2 | Transactions, conflicts, persistence and CLI contracts | `ctest --preset debug -L 'contract|persistence|integration'` |
| 3 | Sample alignment, level, mix and WAV | `ctest --preset debug -L audio` |
| 4 | Realtime deadlines, allocations, underruns, contention and endurance | Future device and isolated benchmark gates in [audio contract](../specifications/09-audio-engine.md) |
| 5 | Platform audio/MIDI and plugin compatibility | Future platform matrix and isolated plugin probes |
| 6 | MCP, authorization and real-agent workflow | Worker Go tests, independent SDK client, desktop integration and separate Codex trial |
| 7 | Visual, keyboard, accessibility and owner musician acceptance | Future isolated desktop runs |

Full API coverage is checked at tier 2: `ctest --preset debug -L contract` runs `[coverage]`, which audits every registered device parameter and exercises the Sampler end to end through public operations. Tier 6 covers the same features through the live gateway and MCP. A feature whose operations or reads are untested at tier 2 or tier 6 has incomplete coverage evidence. See [coverage assessment](coverage-assessment.md).

Add `--parallel` with the number of cores to any core `ctest` command: the `unit` and `audio` tiers are split into eight tests each. Give every test its own temporary folder, because a case with several tags can run in two processes at once. `ctest --preset debug -L scripting` runs Lua programs in real processes and measures their deadlines. Never run VST3 suites side by side on one machine: they fill a machine-wide limit of plug-in hosts.

CI splits the Windows Debug tests over four machines by label (`core`, `desktop`, `vst3-editor`, `vst3-isolation`) in `.github/workflows/ci.yml`. A new program needed by a core test must join the target list of its shard. The sanitizer preset optimizes only the signal, audio and native device libraries. A merge commit on `main` whose files equal its verified branch is compiled and packaged but not tested again.

Use PASS for observed success, FAIL for observed failure, NOT RUN for a check that has not been executed and BLOCKED when a named prerequisite prevents execution. Record configuration, commit, dirty state, toolchain, exact commands, fixture and artifact hashes. Keep functional, audible, graphical and owner observations independent.

For the Windows desktop slice, run `ctest --preset desktop-release -L desktop` for synthetic editor events through real JUCE components. Run `KJ.exe --capture <folder>` for isolated component renders, and `KJ.exe --verify-device <folder>` for optional silent hardware callback evidence. The device probe uses the default endpoint and does not change Windows settings. Inspect the result files after each process exits. Capture scale is an image scale; native DPI transition and owner interaction require independent verification.

Run `ctest --preset desktop-release -L live` with PowerShell 7 available at configure time. The Windows suite starts a separate KJ process over a synthetic project, exercises the actual named pipe, and records workspace and hardware outcomes separately. [Live verification](../verification/windows-live-session.md)

Use the [MCP verification commands](../verification/windows-mcp.md) to run the worker tests, stdio negotiation and independent-desktop suites. Run the authenticated Codex workflow only on an isolated fixture and record it separately from owner acceptance.

Use the [transport verification commands](../verification/windows-transport.md) for shared GUI/IPC/MCP behavior, persistent-state invariants and bounded callback timing.

For API-004, run the audio CTest tier and the independent direct IPC/MCP [feedback workflow](../verification/windows-render-analysis.md). Report numerical parity, background device measurements and native owner acceptance separately.
