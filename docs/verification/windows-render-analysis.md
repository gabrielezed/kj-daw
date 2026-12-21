# Windows render and analysis verification

See the [audio engineering contract](../engineering/render-analysis.md) and [native owner walkthrough](../engineering/mcp.md#compare-a-musical-proposal-with-the-active-revision).

## Candidate and evidence

KJ 0.1.0-alpha.2 was built from clean source revision `e99c93ca826a49dd3e396dc118267fab2a559452` in [PR #4](https://github.com/gabrielezed/kj-daw/pull/4), based on integrated main `c412ea4a64ad401cf7cfcb05aa12e30ffcef8926`. The candidate uses MSVC 19.44.35230 Release x64, Windows build 26200, SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4, Ninja 1.13.2 and the locked Python 3.13 adapter.

| Artifact | SHA-256 |
| --- | --- |
| `.local/build/desktop-render-analysis/kj-desktop_artefacts/Release/KJ.exe` | `51114560591ed8a74fe78f5e48f516e6a0c80f8363eb4904225385191c3c037b` |
| `.local/build/desktop-render-analysis/bin/kj-headless.exe` | `769bfeed3d44f38d0e0285b8ff8c5f51c33ac9663d977998c2cc2d0817e033f4` |
| `tests/fixtures/live-session.kj` | `0846022e814dcbcb913959ec221afa12deaf204cd158a9420ba07b8303657720` |

Logs and provenance are under `.local/reports/render-analysis-e99c93c`. Feedback runs are `audio/ipc-5ouz8jwo` and `audio/mcp-6i8byko_`, each with `desktop-live.txt` and `measurements.json`. The prior API-003 executable still matches its recorded SHA-256. No KJ launch shortcut was found on the inspected user Desktop. Launch the candidate explicitly from the repository root:

```powershell
& .local/build/desktop-render-analysis/kj-desktop_artefacts/Release/KJ.exe --demo
```

| Check | Status | Evidence |
| --- | --- | --- |
| Core, headless, desktop and live IPC regressions | PASS | MSVC Release CTest 7/7. Independent Win32 mouse insertion on a dedicated desktop at 96 DPI. Headless/desktop WAV behavior remains covered. |
| Numerical analysis | PASS | Silence, signed rails, constants, impulse and waveform placement, calibrated sine and orthogonal tone mix, overlap and excerpt equality, pre/post saturation, invalid and single-frame windows. Sine and mixture tolerance is 0.00004 linear. Same-build headless and live measurements agree within 1e-12 absolute. |
| Iterative feedback | PASS | Direct Windows IPC and independent MCP stdio clients queried unsaved material, tested and refined a velocity proposal, applied it through a normal commit, verified candidate/commit measurement and waveform equality, used GUI undo to restore the baseline, and released results. |
| Non-destructive invariants and revision pinning | PASS | The candidate phase preserved the workspace snapshot, revision, allocator, dirty state, undo/redo, fixture bytes, selection, transport and device configuration. A GUI edit advanced the current revision while a 100-second render still reported its admitted base. |
| Resource and authorization handling | PASS | Core queue and PCM budget exhaustion, queued/running cancellation, completion winning a late cancel, expiry and shutdown. Two-process checks covered missing scopes, unrelated grants, stale/invalid candidates, invalid ranges, oversized settings, grant loss, replacement, cancellation, and adapter disconnect. Direct IPC replay and a stalled partial frame were exercised. |
| Adapter and previous runtime | PASS | Adapter unit tests 6/6, independent legacy and modern MCP negotiation, previous MIDI edit workflow and transport workflow through direct IPC and MCP. |
| Playback under offline work | PASS | Small tracked fixture, actual USB Sound Device at 48 kHz, 480-frame blocks (10 ms nominal). Callback kernel during offline work: IPC n=71 with p50/p99/max 9/13/13 µs. MCP n=75 with 9/10/10 µs. Samples are cumulative from playback start. No measured callback kernel exceeded the nominal deadline. |
| Owner-mediated live feedback | PASS | On December 3, 2026 the musician approved the exact scopes in the native dialog for a real desktop session. Codex drove an independent MCP client to query the project, evaluate two clip candidates and refine the proposal against the measured peak. The refined candidate met the peak target. No edit was committed. The client confirmed the original revision, released all results and disconnected with revocation acknowledged. Private project details are omitted. |
| Codex host integration and owner editing workflow | NOT RUN | The live acceptance used an independent SDK client. The Codex host's configured MCP tool approval flow and owner-mediated publication and undo were not exercised in that session. |
| Native scoped dialog and production runtime | NOT RUN | Multi-DPI dialog tests, audible reference review, dense playback, endpoint switching under load, endurance, scheduling jitter and underruns. Existing backlog gates remain open. |
| Final candidate failures | PASS | No failed check in the final suite above. Development failures were corrected and rerun. |

### Measured signal and job performance

The queried original note had velocity 100. The first candidate used 80 and exceeded the requested 60% peak target. Refinement used the measured response and landed within the target. Both external paths produced:

| Version | Peak linear | RMS linear |
| --- | ---: | ---: |
| Baseline and GUI undo | 0.1417279580 | 0.1001352242 |
| First candidate | 0.1133762627 | 0.0801076207 |
| Refined candidate and committed revision | 0.0850245674 | 0.0600812339 |

Ryzen 7 5800X, sparse long-sustain candidate, 192 kHz mono, 19.2 million output and scheduled note-frames, 100 seconds of reference audio. The live fixture used one tone and a three-note chord.

| Measurement | IPC | MCP stdio |
| --- | ---: | ---: |
| Worker render time | 359.70 ms | 359.63 ms |
| Render queue time | 12 µs | 12 µs |
| Worker analysis time | 28.87 ms | 28.98 ms |
| Analysis queue time | 8 µs | 29 µs |
| Render submission round trip | 22.60 ms | 6.43 ms |
| Cancel round trip to accepted status | 24.82 ms | 23.23 ms |
| Process peak working set before/after | 25.1 / 134.6 MiB | 25.1 / 134.6 MiB |

PCM for the long render occupied 38,400,000 bytes. Peak working set covers the whole desktop process. Cancel timing measures acknowledgement, with worker cooperation tested separately. The hardware measurements cover callback execution time during short silent verification runs. They establish neither scheduling jitter nor underruns.

## Reproduce

From the MSVC developer environment at repository root:

```powershell
cmake --preset desktop-release -B .local/build/desktop-render-analysis
cmake --build .local/build/desktop-render-analysis --parallel 6
ctest --test-dir .local/build/desktop-render-analysis --output-on-failure
pwsh -NoProfile -File tools/check-docs.ps1
```

From the former Python service directory with the locked adapter environment installed:

```powershell
$python = '../../.local/mcp-venv/Scripts/python.exe'
$desktop = '../../.local/build/desktop-render-analysis/kj-desktop_artefacts/Release/KJ.exe'
$headless = '../../.local/build/desktop-render-analysis/bin/kj-headless.exe'
& $python -m unittest discover -s tests
& $python tests/conformance.py
& $python tests/live_workflow.py --desktop $desktop --headless $headless --reports ../../.local/reports/render-analysis
& $python tests/transport_workflow.py --desktop $desktop --reports ../../.local/reports/render-analysis-transport
& $python tests/render_analysis_workflow.py --desktop $desktop --headless $headless --reports ../../.local/reports/render-analysis
```

The acceptance harness uses disposable copies of the tracked live-session fixture, private pipes and independent MCP SDK clients. Test-only checkpoints exercise GUI commands and scoped admission. The native consent dialog, independent interactive Codex approvals and owner acceptance require separate evidence.
