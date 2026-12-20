# Connect an MCP client to the open KJ session

The [runtime reference](live-transport.md) includes the scoped playback and combined edit/play walkthroughs. In `kj_connect`, pass `scopes` to request exact runtime permissions. Omit it for legacy project pairing. `kj_query` with kind `plugins` lists discovered VST3 classes by type. Use that type in `inserts.add` (channel 0 is the master) or `devices.assign-instrument`; the desktop loads it on first use. Agent workflow guidance is in the [KJ agent skill](../../services/mcp/skills/kj-daw/SKILL.md). `kj_runtime_discover`, `kj_transport_status`, `kj_transport_latency`, `kj_transport_control` and `kj_device_status` expose the desktop runtime. `kj_transport_latency` reports plug-in delay compensation and needs `transport.read` and `project.read`. `kj_transport_control` takes an explicit `action` and, for seek, integer `position_ticks`.

KJ exposes its Windows live MIDI surface through a local stdio server. An MCP host launches the adapter as a separate process. The adapter requests access to one explicitly chosen desktop endpoint and holds the ticket in memory. The desktop owns the project, authorization, history and playback. See [ADR-009](../decisions/0009-mcp-same-session-adapter.md) and [verification](../verification/windows-mcp.md).

## Install and launch

Install Python 3.13 x64 and PowerShell 7 on Windows. From the repository root, create a workspace-local virtual environment and install the hash-locked dependencies:

```powershell
py -3.13 -m venv .local/mcp-venv
& .local/mcp-venv/Scripts/python.exe -m pip install --require-hashes -r services/mcp/requirements.lock
```

With uv, use `uv venv .local/mcp-venv --python 3.13` and `uv pip sync --python .local/mcp-venv/Scripts/python.exe --require-hashes services/mcp/requirements.lock`. Run the adapter from `services/mcp` with `<absolute-venv-python.exe> -m kj_mcp`. It waits for MCP on stdin. Stdout carries protocol messages and diagnostics go to stderr. Desktop and headless builds are independent of this installation.

Build the desktop with `cmake --preset desktop-release` and `cmake --build --preset desktop-release`. Start `.local/build/desktop-msvc/kj-desktop_artefacts/Release/KJ.exe --demo` for a disposable arrangement. The previously audited API-002 build also speaks live protocol 1. The MCP candidate additionally reports distinct denial, expiry and revocation reasons.

## Configure Codex locally

Put this in a trusted project's `.codex/config.toml`, using your own absolute paths. Start the session from that project. A fresh Codex session starts a new adapter, so request access again. For a one-off CLI run, supply the same `mcp_servers.kj` settings with `codex -c` overrides. See the [Codex MCP guide](https://learn.chatgpt.com/docs/extend/mcp?surface=cli) and [configuration reference](https://learn.chatgpt.com/docs/config-file/config-reference).

```toml
[mcp_servers.kj]
command = 'C:\code\kj\.local\mcp-venv\Scripts\python.exe'
args = ["-m", "kj_mcp"]
cwd = 'C:\code\kj\services\mcp'
```

Use the **Session → Enable Local Access** action in KJ. Open and select a populated MIDI clip. Let the client list endpoints, and tell it the intended PID if multiple desktops are listed. After the adapter requests access, select **Session → Review Connection Request**. Match the label and PID, then choose **Read Only** or **Read and Edit**. Use **Read and Edit** for previews and transactions. The agent should still wait for your edit intent before committing.

Example request:

> Inspect the selected MIDI clip and propose a rhythmically varied arpeggio from its existing pitches. Preserve the original material. Explain the planned timing and accent pattern, preview the ordered changes, and wait for me to authorize the actual edit.

To apply a variation, the agent can first create a separate clip, read the returned ID and new revision, then preview and commit notes in that clip as a second transaction. Choose an appropriate placement and preserve the original clip. Batch-local ID references remain future work. To bring a checkpoint's work into the working music, `kj_history` action `combine` returns operation batches and conflicts ([ADR-042](../decisions/0042-three-way-combination.md)); preview and commit them like any other transaction. The preview receipt reports an observed revision, candidate revision and provisional allocated IDs. It is not a full diff or audio preview.

After an approved edit, inspect the arrangement, play in KJ, press Ctrl+Z and check the restored state with the agent. Ctrl+Shift+Z redoes the edit. Save As to a disposable location and reopen to verify data and grant invalidation. End access with `kj_disconnect` or **Session → Revoke All Access**. **Disable Local Access** closes the endpoint. A pending request can be denied or allowed to expire. Closing a healthy adapter attempts a bounded disconnect. After hard termination use the desktop revoke action, or let its grant expire.

Use an interactive Codex session that can prompt you for approval of MCP tool calls. Codex tool approval controls whether the request reaches the service. KJ's Session dialog independently controls the project's access grant. The audited noninteractive Codex invocation had approval policy `never` and blocked `kj_connect` before the desktop received it.

## Tools and recovery

| Tool | Purpose |
| --- | --- |
| `kj_list_sessions`, `kj_connect` | List candidate pipe names and desktop PIDs. Explicitly select an endpoint and request musician consent. |
| `kj_session_status`, `kj_disconnect` | Inspect the binding, revision, project name, dirty state, milli-BPM, grants and undo/redo availability, or end the binding. |
| `kj_discover_operations` | List all operation names. Pass an operation name to retrieve its field schema, bounds, units, permission and errors. |
| `kj_query` | Query `tracks`, `clips`, `notes`, `sources`, `source_notes`, `tempos`, `meters`, `timing` or `selection`. Use the same session and base for revisioned pages. Clips take a track ID, notes a clip ID, and source notes a source ID as `parent`. For `timing` pass an absolute `tick` and optional `sample_rate_hz` (defaults to 48,000). |
| `kj_preview_transaction`, `kj_commit_transaction` | Submit a session, base revision, and ordered `{name, fields}` objects. Preview is isolated. Commit requires edit scope and publishes one atomic revision. |
| `kj_history` | Discover and invoke [durable history actions](../specifications/08-version-control.md#live-musical-history-v1). Use optional `checkpoint` on project pages and renders. |
| `kj_undo`, `kj_redo` | Move one step in shared desktop history against the supplied session and base. |
| `kj_resolve_write` | Inspect status and musical state first. Choose `discard` to clear a pending receipt, or explicitly `retry` the same payload and ID. A retry can apply an originally unadmitted write. |

IDs and revisions are exact decimal strings. Time uses 960 ticks per quarter note. Note starts are clip-relative. Clip starts are project-absolute. Pitch ranges from 0 to 127 and velocity from 1 to 127. Follow `nextOffset` until null. A revision conflict invalidates any partially collected pages. Refresh and re-plan rather than retrying on a different base. An edit grant covers at most 64 commands and 8,192 new entity IDs per transaction. Large requests fail atomically and must be planned as smaller separate transactions by the caller.

If no endpoint appears, enable local access in the intended desktop running under the same Windows account. If status stays `pending`, check the consent dialog within its 60-second pairing window. A denied, expired or revoked grant requires a new explicit request. Older desktops may report `unauthorized` for those outcomes. A replaced document returns `session` and requires a new binding even if musical IDs match. Grants expire after 30 minutes. An overlapping call gets `busy`. A dropped write response is `uncertain`. No new write will be sent until the caller has inspected status and explicitly resolved it. A cancelled call closes the pipe. A write already admitted by the desktop can still finish.

This version exposes MIDI project queries and changes, separately authorized runtime controls, and reference mono and production stereo audio feedback. File export, event subscriptions, scripting and filesystem operations remain outside the MCP surface.

Set `devices: true` in `kj_discover_operations` for the installed catalog and canonical device operations. Read `kj_query` with `kind: devices` at a revision. In the ordinary transaction tools, pass the declared stable type and parameter IDs and an encoded typed value, such as `"f:0.5"` for a continuous value. `production: true` and `kind: production` retain the numeric compatibility profile. Use `kind: meters_live` with `project.read` and `transport.read` for track and master peaks. Select `profile: production-stereo` in `kj_render_audio` for the production mix, then use the existing analysis and job tools for aligned left and right measurements. Absent a profile the adapter requests reference mono. [Device contract](device-providers.md) · [Audio job contract](render-analysis.md#production-stereo)

On TIME-001 desktops, operation discovery includes `tempo.*-point` and `meter.*-point`. Read the timing pages first and use their decimal-string point IDs for edits. Preview returns provisional `createdTiming` IDs. The `timing` query reports canonical bar/beat/tick, elapsed milliseconds and absolute sample frame. The adapter delegates conversion to KJ. See the [timing contract](timing-maps.md) for units and [transport status](live-transport.md#methods) for playhead tempo and meter.

## Compare a musical proposal with the active revision

Enable local access in KJ's Session menu and pair with `project.read`, `project.write`, `audio.render` and `audio.analyze`. Review the exact scopes in the native dialog. Discover `kj_audio_discover` and read the selected MIDI clip, arrangement placement and current revision. Render the relevant project tick interval through `kj_render_audio`, poll its job, and submit `kj_analyze_audio` against the completed render. Ask for waveform bins only if useful to the comparison. Send the proposed velocity edits as `operations` in a second render request against the same base. Compare equivalent windows and refine the proposal against the numerical objective; for loudness, band balance or stereo image, pass `analyzers` (and `compare_render_id` for the baseline render) to `kj_analyze_audio`, see [listening analyzers](render-analysis.md#listening-analyzers). Ask the musician to approve a separate commit. On conflict, refresh the material and re-evaluate. Release the render and analysis jobs and disconnect.

Example request for Codex:

> Inspect the selected MIDI clip and its arrangement placement. Render an appropriate interval with reference sine synthesis and measure peak and RMS. Propose a velocity transformation that reduces excessive signal peaks while preserving rhythm and harmony. Render and analyze the uncommitted proposal under identical parameters, and refine it if needed. Explain the measured differences and wait for my authorization before applying anything.

Reference sine peak, RMS and waveform describe the measured output. Evaluation of production timbre, plugins, stereo imaging and perceived loudness requires other capabilities. See the [audio extension](render-analysis.md) for units, limits and failure handling.
