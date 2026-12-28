# Connect an MCP client to the open KJ session

## Install and launch

The Windows package `KJ-windows-x64-release` from CI contains `kj-mcp.exe` next to `KJ.exe`, with the agent skill in `skills/kj-daw`. Keep the folder in a stable location on Windows x64. If you have the source tree instead, build it from `services/mcp-worker` with `go build -o kj-mcp.exe ./cmd/kj-mcp` using the Go version in `go.mod`. The client launches this one executable over stdio. Musicians need no Go or Python installation. The executable needs no arguments, working directory, port or credentials. Stdout carries MCP messages and stderr carries diagnostics.

Start KJ and open your project. The desktop owns authorization, playback and edits. The worker connects to one local Windows pipe, verifies the server PID and keeps its ticket in memory. A new process needs fresh approval. You can update the worker independently. A `version` error at connect means the desktop and worker need compatible live protocol, operation API, method schema and extensions (currently v1). A desktop predating typed methods needs an update. See [ADR-045](../decisions/0045-native-mcp-worker.md), [verification](../verification/windows-mcp.md) and the [agent skill](../../services/mcp-worker/skills/kj-daw/SKILL.md).

## Codex

In a trusted project's `.codex/config.toml`, substitute your absolute executable path. Restart the session and check `/mcp`. See [Codex MCP configuration](https://learn.chatgpt.com/docs/extend/mcp?surface=cli).

```toml
[mcp_servers.kj]
command = 'C:\path\kj-mcp.exe'
```

## Claude Code

Run this in PowerShell in your project, then check `claude mcp get kj`. Quote the executable path if it contains spaces. See [Claude Code local stdio servers](https://code.claude.com/docs/en/mcp).

```powershell
claude mcp add kj -- C:\path\kj-mcp.exe
```

## Agent skill

Copy the folder `skills/kj-daw` from the package, or `services/mcp-worker/skills/kj-daw` from the source tree, to `.claude/skills/` for Claude Code or `.agents/skills/` for [Codex](https://developers.openai.com/codex/skills), in the project or in your home directory. It teaches the client the workflow below.

## Approve a session

Use the **Session → Enable Local Access** action in KJ, or let every start do it with **Settings → Agents → Local access when KJ starts**. Open and select a populated MIDI clip. Let the client list endpoints, and tell it the intended PID if multiple desktops are listed. After the worker requests access, select **Session → Review Connection Request**. Match the label and PID, then choose **Read Only** or **Read and Edit**. Use **Read and Edit** for previews and transactions. For explicit permissions, pass `scopes` to `kj_connect` and review each requested scope in KJ. **Allow All in This Session** grants every permission, whatever the client requested, and KJ stops asking about its imports, saves and exports ([ADR-069](../decisions/0069-allow-all-in-this-session.md)). The import, save and export dialogs offer it too, without adding permissions. It ends with the project, the connection, the worker process or **Revoke All Access**. Omit scopes for legacy project pairing. The agent should still wait for your edit intent before committing.

The client sees every tool from the start, also if it lists tools only once ([ADR-071](../decisions/0071-tools-listed-before-approval.md)). Before approval only session listing, connect, status, disconnect and write recovery work. Any other tool says what to do next and changes nothing. Poll `kj_session_status` until authorized. A tool outside the granted scopes returns `permission` and names the missing scope. After approval the tools take their arguments from the connected desktop. If its version differs from the worker, the list can change: the SDK signals `notifications/tools/list_changed`, a tool that the desktop does not know returns `method`, and an argument error names the accepted fields. Request `{"refresh":true}` to reload discovery.

For example, ask the agent to work on a copy.

> Inspect the selected MIDI clip and propose a rhythmically varied arpeggio from its existing pitches. Preserve the original material. Explain the planned timing and accent pattern, preview the ordered changes, and wait for me to authorize the actual edit.

To apply a variation, the agent can first create a separate clip, read the returned ID and new revision, then preview and commit notes in that clip as a second transaction. Choose an appropriate placement and preserve the original clip. Batch-local ID references remain future work. To bring a checkpoint's work into the working music, `kj_history` action `combine` returns operation batches and conflicts ([ADR-042](../decisions/0042-three-way-combination.md)); preview and commit them like any other transaction. `take` only resolves conflicts: keys that match none come back in `unusedTake`. The preview receipt reports an observed revision, candidate revision and provisional allocated IDs. It is not a full diff or audio preview.

After an approved edit, inspect the arrangement, play in KJ, press Ctrl+Z and check the restored state with the agent. Ctrl+Shift+Z redoes the edit. Save As to a disposable location and reopen to verify data and grant invalidation. End access with `kj_disconnect` or **Session → Revoke All Access**. **Disable Local Access** closes the endpoint. A pending request can be denied or allowed to expire. Closing a healthy worker attempts a bounded disconnect. After hard termination use the desktop revoke action, or let its grant expire.

Use an interactive Codex session that can prompt you for approval of MCP tool calls. Codex tool approval controls whether the request reaches the service. KJ's Session dialog independently controls the project's access grant. If the client blocks `kj_connect`, no request reaches KJ.

## Tools and recovery

| Tool | Purpose |
| --- | --- |
| `kj_list_sessions`, `kj_connect` | List candidate pipe names and desktop PIDs. Explicitly select an endpoint and request musician consent. |
| `kj_session_status`, `kj_disconnect` | Inspect the binding, revision, project name, dirty state, milli-BPM, grants and undo/redo availability, or end the binding. |
| `kj_discover_operations` | Without options, list every operation of the most complete profile and every device type (`deviceTypes`) by name. A profile flag such as `routing: true` lists that profile instead. `omittedOperations` names operations outside the listing, and `omittedSections` maps each missing catalog to the flags that return it together with `detail: "full"`. Pass a type ID as `device` to read one device, see [reading one device](#reading-one-device). Pass an operation name to retrieve only its field schema, bounds, units, permission and errors; list fields carry the JSON shape the worker accepts and an `example` that is always valid. `lua` is the same call in a script. |
| `kj_query` | Choose `kind` from the discovered selectors. Read `selection` with just `session` and `kind`. Combine `ordinary_clips` and `pattern_placements` for the full arrangement. Use the same session and base for revisioned pages. Clips take a track ID, notes a clip ID, and source notes and source controls a source ID as `parent`. For `timing` pass an absolute `tick` and optional `sample_rate_hz` (defaults to 48,000). |
| `kj_preview_transaction`, `kj_commit_transaction` | Submit a session, base revision, and ordered `{name, fields}` objects. An optional `as`, such as `$lead`, names what an operation creates for later ID fields. Preview is isolated. Commit requires edit scope and publishes one atomic revision. |
| `kj_run_script` | Run one [Lua program](scripting.md) (`source`, optional `args`, `seed`, `mode`, `step`) on a private copy of the `base` revision, then preview or commit everything it did as one undo step. The reply waits up to 10 seconds, then returns `running` with a `runId`. Follow it with `run_id` and `action`: `status`, `commit`, `cancel` or `release`. Previews need `project.read`, commits `project.write`. |
| `kj_project_plan`, `kj_project_apply` | Submit a session, base revision and a [description](project-descriptions.md) of tracks, groups, inserts and routing. Plan lists the fewest operations that reach it, apply commits them as one undo step. What the description leaves out stays. |
| `kj_history` | Discover and invoke [durable history actions](../specifications/08-version-control.md#live-musical-history-v1). Use optional `checkpoint` on project pages and renders. |
| `kj_undo`, `kj_redo` | Move one step in shared desktop history against the supplied session and base. Commits that repeat one `step` name form a single step. |
| `kj_assets_import_files` | Import up to 64 local audio files (`base`, `files`: list of `{path, name}`) after one confirmation that lists them all. All files are imported in one undo step, or none; every refused file is listed in `details.files` (`file`, `path`, `code`, `message`). Returns `assets` in request order. |
| `kj_assets_import` | Request musician confirmation in KJ to import one local audio file (`base`, absolute `path`, `name`) behind the explicit `assets.import` scope ([ADR-046](../decisions/0046-authorized-audio-asset-import.md)). Returns `assetId`, `sampleRateHz`, `channels`, `frames`, `digest` and the new `revision`. An MP3 adds `encoderDelay`: the silence of the encoder that KJ removed, or `known: false` when the file does not state it. |
| `kj_presets_save`, `kj_presets_rename`, `kj_presets_remove` | Manage the user's [device presets](../decisions/0079-device-presets.md) with the `presets.manage` scope. List them with `kj_query` and `kind: presets`. Recall one with `devices.apply-preset` or `inserts.apply-preset` in a transaction. |
| `kj_presets_export`, `kj_presets_import` | Write a preset to a file that other hosts read, such as `.vstpreset`, or add such a file to the library, after the musician confirms it ([ADR-080](../decisions/0080-preset-files.md)). Both return `state: running` with a `requestId` once approved. |
| `kj_library_list`, `kj_library_rescan`, `kj_library_add_asset`, `kj_library_set_tag`, `kj_library_analyze` | Find sounds in the user's [sample library](../decisions/0115-sample-library.md) with the `library.read` scope, by name and by [detected tag](live-protocol.md#library-filters). With `library.add`, keep a recording in KJ's own folder or correct a tag. Put a sound in the project with `assets.add-from-library` in a transaction. |
| `kj_project_save` | Save the project to its own file (`base`) with the `project.save` scope. |
| `kj_project_save_as`, `kj_export_wav` | Propose a file `name` without a folder and wait for the musician's answer in KJ ([ADR-051](../decisions/0051-agent-save-and-export.md)). A project that was never saved gets a new folder, and KJ asks about its first file even with Allow All ([ADR-094](../decisions/0094-a-folder-for-each-new-project.md)). `destination` in `kj_session_status` names the folder beforehand. The export needs `audio.export`, takes `tick_range` or `section` and optionally `sample_format`, `dither`, `tail`, `silence_db` and `solo` ([ADR-061](../decisions/0061-render-options.md)); without `solo: true` the export ignores Solo, and returns `state: running` with a `requestId` once approved. |
| `kj_export_tracks` | Export tracks and groups as separate files in one new folder after one confirmation ([ADR-074](../decisions/0074-separate-track-files.md)). `effects` is `before`, `after` or `both`, `channels` lists IDs, the rest is as in `kj_export_wav`. |
| `kj_files_status`, `kj_files_cancel` | Follow an export by `request_id` until `completed`, which reports peak, true peak, loudness and clipping, or cancel it. |
| `kj_runtime_discover`, `kj_transport_status`, `kj_transport_latency`, `kj_device_status`, `kj_midi_inputs` | Read [runtime permissions and observations](live-transport.md). Latency needs project and transport read grants. |
| `kj_transport_control` | Pass `action` and, for seek, `position_ticks`, or for loop-pattern, `pattern_id` and optionally `milli_bpm`, a tempo for listening only. |
| `kj_audio_discover`, `kj_render_audio` | Inspect budgets and profiles. Render a `base` revision, optional `checkpoint`, candidate `operations` or the finished preview of a script (`run_id`). Supply `tick_range` with `start` and `end`, or a `section` name, for a window. |
| `kj_analyze_audio` | Supply `render_id`, optional `frame_range` or `section`, `waveform_bins` and `analyzers`. Listening options include `bars`, `events` (attack positions in frames and ticks), `compare_render_id` or `stems`. |
| `kj_analyze_tracks` | Measure the mix, every track and every group per section of a `base` revision in one job, for a whole song. Optional `section` or `tick_range`, `bars_per_section`, `analyzers` and `tracks`. Read `table` from the analysis job result. |
| `kj_analyze_asset` | Read the notes, key candidates, scales, phrases, cuts and tempo of an audio asset (`asset_id`) of a `base` revision, optionally in a `frame_range` of the asset. `summary` returns phrases with their main notes per bar, from `phrase_offset`. Read [`sample`](sample-analysis.md) from the analysis job result. |
| `kj_analyze_fit` | Ask whether an audio item (`region_id`) sits well over the other tracks, or over `tracks`. Optional `milli_bpm` of the recording. Read [`fit`](sample-fit.md) from the analysis job result. Nothing changes until you commit a proposal. |
| `kj_render_to_audio` | Render a track, a group or the master (`channel`) of a `base` revision into a new asset of the project, placed on a new track unless `asset_only` ([ADR-075](../decisions/0075-render-to-audio.md)). Optional `section`, `tick_range`, `items`, `before_effects`, `cut_tail`, `mute_original` and `name`. Needs `audio.render` and `project.write`, no confirmation. Poll `kj_audio_job` with kind `bounce`. |
| `kj_audio_job` | Choose `kind` render, analysis or bounce and `action` list, status, result, cancel or release; bounce has no result or release. Supply `job_id` except for list. Release completed jobs to free capacity. |
| `kj_resolve_write` | Inspect status and musical state first. Choose `discard` to clear a pending receipt, or explicitly `retry` the same payload and ID. A retry can apply an originally unadmitted write. |

IDs and revisions are exact decimal strings. An ID sent as a JSON number is refused, and the error names the type and the string to send. Time uses 960 ticks per quarter note. Note starts are clip-relative. Clip starts are project-absolute. Pitch ranges from 0 to 127 and velocity from 1 to 127. Follow `nextOffset` until null. A revision conflict invalidates any partially collected pages. The conflict lists what changed since your base in `details.changes`, and `kj_query` with kind `changes` pages the full list, or tells you to read again when the base is older than the last 64 revisions. Solo never causes a conflict ([ADR-073](../decisions/0073-solo-is-for-listening.md)). Refresh and re-plan rather than retrying on a different base. An edit grant covers at most 64 commands and 8,192 new entity IDs per transaction. Larger requests fail atomically, and the caller must plan them as separate transactions. A command also has to fit 1,024 bytes. The worker splits a longer note list in `*.add-notes` and `*.replace-notes` into several commands of the same batch, which count toward the 64, and errors still give the index of the operation you sent. It does not split an operation that has an `as` name. Any other command that is too long is refused with code `limit`, its size and, for a list, `itemsThatFit`. Every `limit` from the worker has `details` with `limit`, `actual` and `maximum`. An unknown field that has another name in that operation is answered with that name.

A `version` error names both builds. After an update a client can still run the `kj-mcp` it started before: close the client completely and open it again.

`kj_session_status` reports `workerBuild`, `workerPid` and `desktopBuild`, and adds `buildWarning` when the two builds differ. Tools such as `kj_script_run` or `kj_bounce_submit` belong to a `kj-mcp` from before `kj_run_script` and `kj_render_to_audio`, and cannot work. To remove an old one:

1. List the entries of the client: `claude mcp list` and `claude mcp get kj` for Claude Code, `[mcp_servers.*]` in the project's and your own `.codex/config.toml` for Codex, Settings > Developer for the Claude desktop app.
2. Keep one entry, whose command is the `kj-mcp.exe` beside the `KJ.exe` that you use. Remove the others, for example with `claude mcp remove NAME`.
3. Close the client completely and open it again. `Get-Process kj-mcp | Select-Object Id, Path` in PowerShell shows which ones still run. Each open client has its own.

If no endpoint appears, enable local access in the intended desktop running under the same Windows account. If status stays `pending`, answer the request in KJ within the `approvalSeconds` that `kj_connect` returned. `kj_disconnect` withdraws a pending request, so a new one can start at once. A denied, expired or revoked grant requires a new explicit request. Desktop errors retain their code, message and optional reason. In particular, check `unauthorized` and its `reason` for `denied`, `expired` or `revoked`. Status reports the corresponding binding state. KJ validates duplicate IDs and returns `invalid`. A replaced document returns `session` and requires a new binding even if musical IDs match. Grants expire after 30 minutes, except with Allow All in This Session. `kj_session_status` reports `confirmationRequired`. Calls sent together run one after the other: up to 32 wait, for 30 seconds each, and `kj_disconnect` goes first ([ADR-095](../decisions/0095-calls-take-turns.md)). A `busy` error says what is in the way, and `details.retryAfterSeconds` when trying again helps. A dropped write response is `uncertain`. No new write will be sent until the caller has inspected status and explicitly resolved it. A cancelled call closes the pipe. A write already admitted by the desktop can still finish. Keep the same worker alive for recovery. Retry preserves the original bytes and ID. Discard only forgets the pending request. Neither action runs automatically. For `runtime_uncertain`, inspect transport status. For `audio_uncertain`, list jobs before deciding what to submit.

This version exposes MIDI project queries and changes, per-file confirmed local audio import (`assets.import`), save and WAV export under a proposed name after confirmation, separately authorized runtime controls, and reference mono and production stereo audio feedback. Writes to a path chosen by the client, directory listing, arbitrary file reads, and event subscriptions remain outside the MCP surface.

Read [editor windows v1](live-transport.md#editor-windows-v1) through `kj_session_status` after a conflict. An unresponsive editor may still recover. Only the musician can discard its uncommitted changes.

With `project.read`, `kj_session_status` and the `plugins`, `resources` and `routing` queries expose [device hosting v1](live-transport.md#device-hosting-v1). For a failed restartable slot, the musician can authorize `kj_transport_control` with `action` set to `restart-effect` and the current `session`, `channel`, `slot`, `type` and `generation` strings. For a failed track instrument (slot zero), use `restart-instrument` and omit `slot`. Both actions require both transport scopes. Poll for completion and never retry a lost response blindly.

Read `plugins` with `kj_query` to find VST3 types for `inserts.add` or `devices.assign-instrument`. KJ loads each type on first use. Then pass the type as `device` to `kj_discover_operations` for its parameters. `kind: device_values` with `channel`, `slot` and an optional `filter` reads what the device shows for its current values, also those that only a preset holds. `kind: device_value_for_text` with `parameter` and `text` returns the `argument` for a text such as `120 Hz` ([ADR-078](../decisions/0078-readable-device-values.md)). `hiddenSettings: true` says that the device also keeps settings that KJ cannot read; its `label` and last `preset` are the words for them, `current: false` once the settings changed ([ADR-105](../decisions/0105-device-labels.md)). Read `kj_query` with `kind: devices` at a revision. In the ordinary transaction tools, pass the declared stable type and parameter IDs and an encoded typed value, such as `"f:0.5"` for a continuous value. `production: true` and `kind: production` retain the numeric compatibility profile. Use `kind: meters_live` with `project.read` and `transport.read` for track and master peaks. Select `profile: production-stereo` in `kj_render_audio` for the production mix, then use the existing analysis and job tools for aligned left and right measurements. Absent a profile the worker requests reference mono. [Device contract](device-providers.md) · [Audio job contract](render-analysis.md#production-stereo)

On TIME-001 desktops, operation discovery includes `tempo.*-point` and `meter.*-point`. Read the timing pages first and use their decimal-string point IDs for edits. Preview returns provisional `createdTiming` IDs. The `timing` query reports canonical bar/beat/tick, elapsed milliseconds and absolute sample frame. The worker delegates conversion to KJ. See the [timing contract](timing-maps.md) for units and [transport status](live-transport.md#methods) for playhead tempo and meter.

### Reading one device

`kj_discover_operations` with `device` returns `device` with its parameters and operations, `total` and `nextOffset`. Its size does not depend on the other loaded devices.

| Argument | Effect |
| --- | --- |
| `parameter` | Only parameters whose ID or label contains this text, ignoring case. |
| `offset`, `limit` | One page of up to 128 parameters. Follow `nextOffset` until null. |
| `detail` | `summary` (default) gives each parameter's ID, label, type, unit, range, default, choices and `automatable`. `omittedFields` names what was left out. `full` returns every field KJ publishes, such as `description`, `activeWhen`, `constraints`, `scale` and operation arguments. |

Without `device`, `detail: "full"` adds the complete `instrumentTypes` and `effectTypes` to a listing. With plug-ins loaded this can reach hundreds of kilobytes.

## Compare a musical proposal with the active revision

Enable local access in KJ's Session menu and pair with `project.read`, `project.write`, `audio.render` and `audio.analyze`. Review the exact scopes in the native dialog. Discover `kj_audio_discover` and read the selected MIDI clip, arrangement placement and current revision. Render the relevant project tick interval through `kj_render_audio`, poll its job, and submit `kj_analyze_audio` against the completed render. Ask for waveform bins only if useful to the comparison. Send the proposed velocity edits as `operations` in a second render request against the same base. Compare equivalent windows and refine the proposal against the numerical objective; for loudness, band balance or stereo image, pass `analyzers` (and `compare_render_id` for the baseline render) to `kj_analyze_audio`, see [listening analyzers](render-analysis.md#listening-analyzers). Ask the musician to approve a separate commit. On conflict, refresh the material and re-evaluate. Release the render and analysis jobs and disconnect.

Example request for Codex:

> Inspect the selected MIDI clip and its arrangement placement. Render an appropriate interval with reference sine synthesis and measure peak and RMS. Propose a velocity transformation that reduces excessive signal peaks while preserving rhythm and harmony. Render and analyze the uncommitted proposal under identical parameters, and refine it if needed. Explain the measured differences and wait for my authorization before applying anything.

Reference sine peak, RMS and waveform describe the measured output. Evaluation of production timbre, plugins, stereo imaging and perceived loudness requires other capabilities. See the [audio extension](render-analysis.md) for units, limits and failure handling.
