# Windows MCP verification

## Go worker, 21 December 2026

Windows x64, Release desktop built from ea0a2c2, worker built with Go 1.27.5. The Python SDK 2.3.0 client is the test harness only.

| Check | Status | Evidence |
| --- | --- | --- |
| Dual-server parity | PASS | Every workflow passed against the Python adapter and `kj-mcp.exe` in [CI for ea0a2c2](https://github.com/gabrielezed/kj-daw/pull/65/commits/ea0a2c248f86a8776a89679c52f7e5dc30c1f679), before the adapter was removed. |
| Worker-only workflows | PASS | `tools/test-mcp.ps1`: conformance, live, vst3, transport, pattern, timing, production, provider, assets, history, channel_rack, render_analysis and retained. |
| Client configuration | PASS | Codex app-server on an isolated profile was denied, then authorized, and read two tracks from the desktop through this worker, with Python excluded from `PATH`. Claude Code completed the stdio handshake with the earlier ea0a2c2 worker, as recorded in #65. |
| CI package | PASS | `KJ-windows-x64-release` from [#69](https://github.com/gabrielezed/kj-daw/pull/69) (8ecd3bf): hashes and revision match, and its `kj-mcp.exe` passed conformance and live against the local verification desktop. The packaged `KJ.exe` was checked by hash only. |
| Model-driven musical task | PASS | Claude chose and issued each call from its session through a small SDK stdio client, using that packaged worker and the disposable `--verify-mcp-agent` desktop. It read the selected C major chord, previewed and committed a new clip, then previewed and committed 15 notes in a syncopated two-bar arpeggio. It read both clips back, undid and redid the notes, rendered and measured both passages, released the jobs and disconnected. The desktop confirmed the original chord unchanged, only source pitches and shared history. |
| Same task with Codex | BLOCKED | `codex_workflow.py` stopped on the account usage limit before any KJ call. The owner then asked Claude to run the task instead. |
| Task inside the Claude Code or Codex MCP client, human consent, listening, installer | NOT RUN | The fixture grants access automatically. Consent and listening need the owner. |

```powershell
cd services/mcp-worker; go build -o ../../.local/kj-mcp.exe ./cmd/kj-mcp; cd ../..
python -m pip install --require-hashes -r tests/mcp/requirements.lock
./tools/test-mcp.ps1 -Build <build> -Configuration Release -Reports .local/reports/mcp -Server .local/kj-mcp.exe
```

The rest of this page is the original record of the removed Python adapter (ADR-009).

## Candidate identity

Windows x64 build 26200, MSVC 19.44.35230 Release, Windows SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4 and Ninja 1.13.2. KJ reports `0.1.0-alpha.2`, clean source `ea1659f8ad84ffd898bc2c0662e0e34756d42670`. Adapter `0.1.0` uses CPython 3.13.18, MCP SDK 2.3.0 and pywin32 311. MCP wire negotiation is independent of live IPC, operation API and project format, which each remain at version 1.

| Artifact | SHA-256 |
| --- | --- |
| `.local/build/desktop-mcp/kj-desktop_artefacts/Release/KJ.exe` | `19c009cb4ce17fc47b0eaabecc732acfae14c0e684d087b0e0a0126db3d69a07` |
| `.local/build/desktop-mcp/bin/kj-headless.exe` | `1a0a89031fdfc99bb30051ad1fed9d7c4577f44f25a3edc302f94e4c7240ed94` |
| Tracked and bundled `live-session.kj` | `0846022e814dcbcb913959ec221afa12deaf204cd158a9420ba07b8303657720` |
| Adapter `requirements.lock` | `f8ceb3128c026ee61bb963f710f7c0ae63cc6aa9d628a7fc8a7d2c4ac9720a03` |

Evidence from 2026-12-02 is under `.local/reports/mcp-ea1659f`, with desktop/client output in `mcp-k21qi3zf`. The inspected capture `external-edit.png` SHA-256 is `0e794c9164ff9a5989890bd85de7aa5eaebd7a0fdd3a279829d9038d39cf8f81`. The saved fixture SHA-256 is `00cafe7050905037f089f150323708798cb01fa5019986a97cd687dbbe7fe9ff`. The pre-existing live and MIDI binaries matched their recorded hashes. The formerly recorded `KJ Desktop.lnk` was absent from the user and public Desktop locations checked, so a deployed shortcut target could not be verified.

## Results

| Layer | Status | Evidence |
| --- | --- | --- |
| A. Adapter contract | PASS | Four unit tests for record framing, escaping, exact IDs, bounds, malformed or uncorrelated replies, credential redaction and exact-payload replay after a lost receipt. |
| B. Independent MCP conformance | PASS | A separate SDK client negotiated MCP 2025-11-25 and 2026-07-28 over stdio, listed 11 tools and received a structured argument error. An oversized transport frame closed without echo. |
| C. Live integration | PASS | Two desktop PIDs listed and the intended one selected. Separate server processes exercised read-only, pending, denied, expired, revoked and replaced-session states, paginated unsaved data, registry parity and all 16 operations through live preview. Verified atomic rejection and no implicit commit, competing revisions, cancellation and shutdown with work pending. |
| D. Desktop and callback | PASS | Commit changed pitch and velocity, then removed and inserted a note and moved a clip. The workspace rejected a stale piano-roll drag and shared history, save and reopen. A USB Sound Device ran at 48 kHz with 480-sample buffers. The callback measured the level change, silence after removal and signal after insertion before clearing output. Seek and stop passed. A separate Win32 peer run inserted two notes at 96 DPI. |
| Existing suite | PASS | MSVC Release CTest 7/7, including the previous PowerShell IPC client, core, persistence and audio. |
| E. Independent Codex startup and status | PASS | Codex CLI `0.171.0-alpha.13.2` loaded the configured stdio tools and successfully invoked `kj_session_status` on the isolated fixture. |
| E. Codex musical write | BLOCKED | The harness exited 1 because Codex rejected `kj_connect` with “MCP tool call requires approval, but approval policy is never”. The request never reached KJ. See `codex-_ttysooy/codex-events.jsonl`. |
| F. Owner acceptance | BLOCKED | Needs an interactive musician to verify native consent, hear the variation, undo it and close the previous acceptance gates. |
| Additional stress and platform tests | NOT RUN | Native consent interaction at multiple DPIs, different user or remote host, sustained adapter load and measured audio scheduling deadlines. |
| Candidate failures outside the blocked Codex experiment | PASS | No failed checks in the cited final runs. Probe errors in the SDK mode and Win32 flag lookup were fixed before this candidate. |

## Commands

Install the [locked service environment](../engineering/mcp.md). From a prepared MSVC shell at the repository root, run `cmake --preset desktop-release -B .local/build/desktop-mcp`, `cmake --build .local/build/desktop-mcp --parallel 6`, and `ctest --test-dir .local/build/desktop-mcp --output-on-failure`. The audited setup reused the pinned JUCE and Catch2 sources under `.local/build/desktop-msvc/_deps`. Use `tools/test-native-midi.ps1` with the candidate executable to reproduce the Win32 peer check.

The adapter unit tests, conformance and live workflow then ran from the former `services` package. Use the commands above on a current checkout.

The SDK client is a separate process from each adapter and desktop instance. The desktop harness copies a tracked synthetic fixture into a fresh evidence directory. Scripted approval, blocking checkpoints and an accelerated permission clock are confined to its test mode. The normal Session menu requires the musician's decision. Component keyboard and drag events, a silent hardware callback, and independent Codex behavior are separate evidence.

For the optional authenticated experiment, run `tests/mcp/codex_workflow.py` with the same Python, desktop and reports paths, plus `--codex (Get-Command codex).Source`. The script starts an isolated desktop with a copied chord fixture and an ephemeral CLI in an empty working directory. To complete musical acceptance, use the [interactive owner walkthrough](../engineering/mcp.md) with a Codex session able to request tool approval.
