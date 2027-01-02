# Headless loop export verification

Stage 3 of #338 step 2 ([ADR-156](../decisions/0156-mono-loudness-and-loops.md)), branch
`deepseek/headless-004-loop`. Windows 11 x64, MSVC 19.44 Release `desktop-release` with warnings as errors.
All results below are measurements or file comparisons; no listening claim is made.

## What was added

- `WaveExportOptions::loop` and `export_wave`/`write_production_wave` route production WAV loop requests to
  `write_loop_wave` in the new `modules/audio/loop_render.cpp`. A loop range must have a constant tempo from the
  start of the song, at least one frame, a production switch (`--stereo` or `--mono`), tail `auto` or `cut`,
  and WAV format. `--tracks`, `--versions`, FLAC, OGG and MP3 refuse the option before writing.
- `prepare_loop_render` builds a synthetic timeline repeating the events whose start lies in `[A, B)`:
  MIDI clips contribute only notes starting in the window (long clips do not overlap themselves), pattern
  placements are expanded into clips, automation lanes wrap periodically, and audio items starting in the
  window repeat. Earlier passes provide up to 10 s of warm-up (at least one full preceding pass); the written
  pass keeps the original tick phase (`base - A` is a whole number of tick periods at the sample rate).
- `write_loop_wave` writes exactly the range frames (`(L+R)/2` and one channel for `--mono`, static target gain
  when requested), records the largest wrap sample step and the largest difference against the following pass,
  and warns when the following pass differs or has a different frame count. Free-running modulation is detected
  by that comparison rather than by naming concrete devices in generic code.
- `wave_writer.hpp` writes a 68-byte `smpl` chunk (60-byte payload) before `data`: one forward loop, start `0`,
  inclusive end `frames - 1`. Mono 24-bit WAV keeps its RIFF pad byte and loop WAVs refuse shortening.
- `skills/kj-headless/examples/loop.lua` now writes one four-bar phrase and marks it `Loop`; the guide, skill,
  production-export docs, package smoke test, backlog, CHANGELOG and ADR-156 were updated; generated state was
  regenerated.

## Checks

| Check | Result | Observation |
| --- | --- | --- |
| Configure and build `desktop-release` | PASS | Full build all targets with warnings as errors: `kj-headless`, `kj-tests`, `kj-desktop`, `KJ Provider Verification` and probes. |
| New unit tests | PASS | `kj-tests "[loop]"`: 8 test cases, 198 assertions. Covers dry loop, mono loop, long reverb, synced delay, sidechain, loop longer than 10 s, 44.1 kHz at 105 BPM, free shared LFO warning, fractional-length warning inputs, long MIDI clips, pattern placements, `smpl` fields, report fields, refusal rules and target/mono combinations. |
| Existing unit tests | PASS | `[export]`: 39 cases, 16,789 assertions (includes the 8 loop cases; prior 31/16,591 unchanged); `[delivery]`: 7 cases, 16,226 assertions. |
| Headless loop integration workflow | PASS | `ctest --preset desktop-release -R "^headless-loop$"`: 2.19 s. Runs `loop.lua`, checks 480,000 frames, report fields, `smpl` size/count/end `0x000752ff` (479,999), mono loop target `-20`, fractional refusal-free invalid option checks, and that refused outputs leave no files. |
| Existing delivery/meter tests | PASS | `ctest --preset desktop-release -R "^(headless-loop|headless-delivery|headless-loudness-meter)$"`: 3/3 passed; Stage 2 FFmpeg 9.0.2 measurement still passes. |
| Old request byte identity | PASS | `evening-study.kj --stereo --range 0 3840 --format pcm24 --dither --tail trim --silence-db -72 --report --loudness` gives WAV SHA-256 `624bfc82495f323a69b3af7989a4eb438ad0ce5ac869560977f3f2699d511d4d`, identical to stages 1 and 2. |
| Full desktop CTest | FAIL (known/unrelated local) | `ctest --preset desktop-release --parallel 2`: 59 passed, 1 skipped, 5 failed. New `headless-loop` passed. Failures: `vst3-abi-workflow` (local `KJ --verify-vst3` produced no output), `vst3-folders-workflow` (passes when rerun serial), `vst3-editor-isolation` (`outsider did not get the foreground`), `production-desktop-workflow` (`Three groups do not fit in the mixer`), `history-faults` (2 cases: `A part of the version history is damaged and cannot be opened: bbe9f6f7` and `Thinning old moments ...`). Same environment failures recorded in stage 1 verification. |
| Documentation and generated state | PASS | `pwsh -File tools/check-docs.ps1` and `tools/generate-agent-state.ps1 -Check` after regenerating CLI usage. |
| Windows static package and clean extraction | PASS | Static package rebuilt; archive SHA-256 `c87542d11aced65be168116edf85e78f9812730e83847392c25ca66102e67f11`. `tools/test-headless-package.ps1` PASS: checksums, notices, version, four examples, mono delivery and stereo/mono loop export twice with identical hashes. |
| Linux Release, ASan/UBSan, TSan, Windows CI | NOT RUN locally / PR CI | WSL unavailable; PR CI runs Linux release, sanitizers, Windows shards and package jobs. |
| Owner listening and game-engine loop | NOT RUN | No listening or ten-repeat game-engine test was done; loop seamlessness is measured only by finite-sample wrap/pass comparisons. |

## Accuracy and speed observations

| Case | Result |
| --- | --- |
| Dry loop vs steady manual pass | Exact WAV data equality; 16,000 frames. |
| Long MIDI clip (3 cycles, range middle cycle) vs steady manual pass | Exact WAV data equality; 16,000 frames, no warnings. |
| Pattern placement vs equivalent clip | Exact WAV data equality; 16,000 frames, no warnings. |
| Long loop (> 10 s, 12 s) vs manual pass | Exact WAV data equality; 96,000 frames. |
| 44.1 kHz, 105 BPM, 8 beats | Exact WAV data equality; 201,600 frames; no warnings. |
| Reverb, synced delay and sidechain loops vs steady manual pass | Max sample difference within `1e-5` in all three sections; no pass warning. |
| `loop.lua` stereo guide render | 480,000 frames (10 s), 48 kHz, 16-bit stereo, `loopBoundaryStep` `0.000360510312020779`, `loopPassDifference` `0`, `loopWarnings` `[]`, `integratedLufs` `-22.71`, peak `-6.59 dBFS`, 0 clipped samples. |
| `loop.lua` mono target `-20 LUFS` | 480,000 frames, 1 channel, `loopBoundaryStep` `0.000335442833602428`, `loopPassDifference` `0`, `loopWarnings` `[]`, `integratedLufs` `-20.00`, true peak `-1.03 dBTP`, gain `+5.799 dB`, not capped. |
| Fractional-length check (`evening-study.kj --range 0 960`, 48 kHz) | Written 26,666 frames; following pass 26,667 frames; both length and `0.009304` pass-difference warnings reported rather than hidden. |
| Guide loop render time (local warm single run) | Loop `0.53 s` vs plain section render `0.23 s` (loop renders pre-roll and a following pass). Not a benchmark. |

## Decisions, omissions and uncertainties

- Generic loop code names no concrete instrument, effect or parameter: free-running modulation is reported from
  the measured following pass, so a free LFO aligned exactly with the loop period may produce no warning even
  though it is free-running. Static non-periodicity is not guessed.
- Audio regions repeating are those whose start lies in the range; an audio item starting before the range is
  not sliced and produces a warning. Pattern placements are expanded to clips; tempo must be constant from the
  start of the song; meter changes inside the range are not modelled (the meter at the range start is used).
- A range whose tick length is not a whole number of frames cannot loop at one exact frame count; the written
  pass keeps the first pass and the warning reports the following pass length difference.
- Loop options are exposed through the shared `WaveExportOptions`/`export_wave` contract and the headless CLI;
  the desktop Render panel and live `export.wav` words do not yet expose a Loop control (live/MCP keep the stage 2
  mono/target words). No project format change.
- Owner listening, a ten-repeat game-engine loop check and clean-machine verification remain open.
