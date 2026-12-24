# Windows live protocol 1

The [runtime extension](live-transport.md) adds scoped pairing, permission discovery and transport/device methods to protocol 1. Legacy pairing grants project scopes only. Preview, commits and runtime controls use distinct semantics.

This protocol binds a client to the open desktop workspace. The [Universal DAW API](../specifications/05-universal-api.md) still owns musical commands, field encoding and units. The API and transport have independent versions.

## Connection and framing

Enumerate local named pipes matching `kj-live-v1-<desktop PID>`. Connect to `\\.\pipe\<endpoint>` in duplex byte mode. Each connection carries one request. Send an unsigned 32-bit little-endian byte count followed by that many UTF-8 bytes, with no BOM or embedded NUL. Read the response with the same length prefix. Once you have received all response bytes, send one NUL byte or close. The server disconnects after the acknowledgement, disconnect or output deadline. Keep the connection open while waiting for the result.

Requests have one bounded header record, followed by a batch for preview, commit or candidate render:

```text
KJ-LIVE 1 <requestId> <method> <sessionId> <ticket> [fields...]
```

Fields use ASCII whitespace separators. Decimal identifiers are unsigned and the request ID must be positive. Use `-` for unused session or ticket fields. Record termination may be LF, CRLF or end-of-frame. Quoted labels follow the command name escaping rules and are limited to 64 UTF-8 bytes. Commit and preview put the base revision in the header and begin the following record with `KJ-EDIT 1`. Every command is an unmodified registry record. Limits are 70 KiB per request, 1,024 bytes per record, 64 commands, 8,192 new entity IDs per transaction and 2 MiB per response. Queries page at most 128 entities.

The endpoint admits one connection at a time. Request reads and response writes each have a two-second deadline. Control response waiting is bounded to five seconds. The desktop polls one mailbox slot at 30 Hz. A request disconnected or timed out before dispatch is discarded once the worker observes it. After dispatch, publication is atomic and delivery may fail independently. Disable, revoke and document replacement invalidate pending work at the control thread before it starts a mutation.

## Discovery and authorization

Hello advertises the discovery extension versions before consent. Hello and the `live` object in every API profile advertise `methodSchemaVersion: 1`. Each method retains `parameters` and adds ordered `fields` with `name`, `type`, `optional` and applicable bounds, defaults, enum choices or patterns. Defaults let clients fill required wire positions. Revisions and IDs use decimal strings. A batch follows the header with the `follows` signature and ordered command records. Audio ranges select the paired endpoints and candidate sources require a batch. History action variants derive from the same registry as `history.discover.operations[].fieldSchema`. The latter retains its original string `fields`. Optional `queryKind` gives the compatibility page selector and `sequence` identifies write, runtime or audio delivery semantics. For history, use the action's mutation flag. Runtime and audio discovery expose their corresponding subsets.

| Method | Header fields | Access and result |
| --- | --- | --- |
| `session.hello` | — | Public. Returns `protocol`, `apiVersion`, `session` and `endpoint`. |
| `session.request` | Quoted client label | Public with the discovered session ID. Returns a random `ticket` and `approvalSeconds`, the time the musician has to answer. |
| `session.describe` | — | Read. Returns session/API identity, `projectName` (the name KJ shows: the file name once saved), `storedName` (the name inside the project), `revision`, `milliBpm`, `trackCount`, `markerCount`, `dirty`, `fileName` (null when never saved), `saveAsRequired` (true when `project.save` has no file to write), `canUndo`, `canRedo`, `undoStep` and `redoStep` (names of the next steps, empty when unnamed), `soloTracks` (IDs of the soloed tracks), `permissions` and `confirmationRequired` (false when the musician chose Allow All in This Session). |
| `api.discover` | — | Read. Returns the 29-operation legacy command schema plus `live` method, permission and limit descriptors. `live.timingVersion: 1` advertises the timing extension. |
| `api.discover-timing` | — | Read. Returns the 37-operation command schema including the eight timing operations and their typed point IDs. |
| `api.discover-production` | — | Read. Returns 44 operations and typed instrument parameter descriptors. Negotiated by `live.productionVersion` equal to 1. |
| `api.discover-devices` | — | Read. Returns 45 canonical operations and installed descriptors keyed by qualified type and stable parameter IDs. Negotiated by `live.deviceVersion` equal to 1. |
| `api.discover-routing` | — | Read. Negotiated by live.routingVersion 1. [75-operation profile](api-coverage.md#routing-profile). |
| `routing.list` | revision offset limit | Read. Paged channel destinations and insert state. An insert with a key input reports `key` with `source` (`"0"` for none) and `pre`. |
| `api.discover-patterns` | — | Read. Returns the 63-operation descriptor profile. Negotiated by `live.patternVersion` equal to 1. |
| `production.tracks` | `revision offset limit` | Read. Returns a page with instrument `type`, named parameter values and each track's mixer state, plus `master.gain` and the available instrument descriptors at the requested revision. |
| `devices.tracks` | `revision offset limit` | Read. Returns a page of canonical slot state, including the string type, schema, availability, typed values and opaque byte count, along with mixer state and installed descriptors. |
| `transport.meters` | `revision offset limit` | Requires `transport.read` and `project.read`. Returns a page of addressed stereo peaks and clipping flags, master readings and the transport generation. The first page adds `effects`: `channelId`, `slotId`, `type` and `readings` of each running effect that measures something, and `spectra` for its signals: 31 third-octave levels in dBFS from 20 Hz to 20 kHz ([ADR-072](../decisions/0072-signals-of-running-effects.md)). |
| `session.disconnect` | — | Any valid grant or pending ticket. Revokes the caller's grant, or withdraws its pending request and frees the pairing slot, and acknowledges with `disconnected`. |

When KJ is minimised or in the background, the desktop can issue one Windows notification per connection ticket, import, Save As or export request (Session > System Notifications, on by default). Only a local numeric identifier and bounded plain text reach the shell. The untrusted client label and project name are stripped of controls and angle brackets, limited to 48 UTF-16 units each and replaced with generic text if path-like. Imports show a count, and saves and exports name only the project, without file names or paths. KJ withdraws the notification on answer, cancellation, expiry or invalidation. A click restores KJ and opens review only for the same pending request. Delivery and clicks never change consent, deadlines or protocol responses.

Enabling access is explicit and resets on process restart. The application allows one pending pairing for five minutes and up to four active grants. A footer button announces a pending request; it and the Session menu open the approval dialog. Clients read the window from `approvalSeconds` instead of assuming it. Until approval, an authenticated call with the pending ticket receives `pending`, except `session.disconnect`. After approval, the ticket is a bearer credential with `project.read` or both `project.read` and `project.write`. Grants expire after 30 minutes from approval. The musician can instead choose **Allow All in This Session** ([ADR-069](../decisions/0069-allow-all-in-this-session.md)): on a connection it grants every permission, whatever the client requested, and on any request it stops further confirmations for that client and replaces the time limit with the life of the process that requested access. Requests then pass through `pending` without a dialog, so clients poll as usual. Denial, revocation, disabling and project replacement invalidate the ticket. New/Open and reopening the same file rotate the session ID. Save and Save As retain it. The project name is descriptive. Project records have scoped entity IDs and no separate persistent project UUID.

An `unauthorized` error can carry an optional `reason` of `denied`, `expired` or `revoked` for one of the last 16 invalidated tickets within the current session. Older clients can continue checking the same error code. Replaced project requests still return `session`. Unknown tickets and evicted reasons return the ordinary `unauthorized` error.

A `permission` error names the missing scope in its message and carries `details` with `required`, the scope the call needs, and `granted`, the scopes the grant holds, for example `{"required":"assets.import","granted":["project.read","project.write"]}`. Discovery lists each method's `permission` and whether it is `granted`, so a client can request every scope it needs in one approval.

An error from one command of a batch starts its message with `command N (operation)` and carries `details` with `command` (zero-based index) and `operation`. When a field could not be read, `details` also has `field`, `expected` (its discovery type or encoding) and `received` (the value, cut to 80 bytes, absent when the field is missing). Rules checked on the finished batch, such as device constraints, have no command and no `details`.

The body of `assets.import-files` starts with `KJ-IMPORT 1` and lists one `"path" "name"` record per file. Its errors carry `details` with `file` (zero-based position) and `path`.

The pipe requires the Windows process user's SID and rejects remote transport at creation. The single first instance remains open while enabled. Public methods disclose no project data. The ticket is returned only to the requesting connection and is kept out of logs, command-line arguments and discovery. Keep it in client memory. The PID and label help identify the request to the musician. Software with the same account privileges can still interfere with or impersonate other local software.

## Queries and transactions

| Method | Header fields | Access and result |
| --- | --- | --- |
| `tracks.list` | `revision offset limit` | Read. Track `id` and `name`. |
| `clips.list` | `revision trackId offset limit` | Read. Clip `id`, `name`, absolute `start`, `length` and `sourceId`. Returns a version error on arrangements with whole-pattern placements. |
| `clips.list-ordinary` | `revision trackId offset limit` | Read. Ordinary clips in a track. Combine with `pattern-placements.list` for complete arrangement coverage. |
| `automation.list` | `revision offset limit [channelId]` | Read. Paged automation lanes of tracks, groups and the master, or of one channel when the optional trailing `channelId` is given (`0` for the master; an unknown channel returns `missing`): `channelId` (`0` for the master), `channelKind`, `slotId` (`0` for the channel mixer), `parameter`, `unit` (`centi-dB`, `permille`, `millionths`, or thousandths of a real unit such as `thousandths of Hz`) and `points` (`tick`, `value`, `curve`). Edit with the `automation.set` operation, which replaces one lane; `none` removes it. |
| `plugins.list` | `revision offset limit` | Read. Paged plug-in classes found by automatic discovery: `type`, `name`, `publisher`, `kind` (`instrument` or `effect`) and `loaded`. `transaction.preview`, `transaction.commit` and candidate renders load an offered type named by `inserts.add` or `devices.assign-instrument` before validating, exactly as choosing it in the desktop does ([ADR-030](../decisions/0030-automatic-plugin-discovery.md)). |
| `patterns.list` | `revision offset limit` | Read. Pattern `id`, `name`, `length` and `laneCount`. |
| `pattern-lanes.list` | `revision patternId offset limit` | Read. Ordered lane `id`, `name`, `trackId` and `sourceId`. |
| `pattern-placements.list` | `revision offset limit` | Read. Placement `id`, `patternId` and absolute `start`. |
| `transport.restart-instrument` | `channelId "type" generation` | Requires `project.read` and `transport.control`. The track instrument has implicit slot zero. Discover in `api.discover-routing`. |
| `transport.restart-effect` | `channelId slotId "type" generation` | Requires `project.read` and `transport.control`. [Device hosting v1](live-transport.md#device-hosting-v1) uses the runtime request sequence. Discover in `api.discover-routing`. |
| `transport.loop-pattern` | `patternId` | Requires `transport.control`. Starts a transient loop at pattern tick zero and returns the transport receipt. |
| `midi.notes.list` | `revision clipId offset limit` | Read. The clip's source note `id`, source-relative `start`, `duration`, `pitch` and `velocity`. |
| `sources.list` | `revision offset limit` | Read. Source `id`, `name`, `length`, reference count `uses` including lane bindings, and `noteCount`. |
| `sources.notes.list` | `revision sourceId offset limit` | Read. Same source note records, including unplaced sources. |
| `sources.controls.list` | `revision sourceId offset limit` | Read. MIDI control points of a source, one row per point: `control` (`pitch-bend`, `pressure` or `cc0` to `cc119`), `tick`, `value` and `curve`. `sources.list` names the controls each source has. |
| `tempo.list` | `revision offset limit` | Read. Tempo point `id`, absolute `start`, `milliBpm` and `ramp` (true when a linear ramp runs from this point to the next, set by `tempo.set-ramp`). |
| `meter.list` | `revision offset limit` | Read. Meter point `id`, absolute `start`, `numerator`, `denominator`. |
| `markers.list` | `revision offset limit` | Read. Markers in project order: `id`, `name`, absolute `start` and `length` in ticks. Length 0 is a point marker, otherwise a [named section](../decisions/0052-named-sections.md). |
| `timing.position` | `revision tick sampleRateHz` | Read. Echoes revision, tick and rate. Returns effective `milliBpm`, decimal strings `sampleFrame` and `elapsedMillis`, and `musicalPosition` with `bar`, `beat`, `beatTick`, `barStart`, `barEnd`, `numerator`, `denominator`. |
| `devices.describe` | `revision "type" offset limit ["filter"]` | Read. One loaded instrument or effect as `device`, with its `role`, operations and a page of the parameters whose ID or label contains the filter, ignoring ASCII case. Returns `revision`, `total`, `offset` and `nextOffset`. Long texts can end a page before `limit`. A type that is not loaded returns `missing`. Discovery and track pages mark a device with `parametersOmitted: true` and `parameterCount` when its parameters do not fit the reply ([ADR-060](../decisions/0060-device-description-budgets.md)). |
| `devices.query` | `revision channelId slotId "operation" "arguments"` | Read. Runs a query that the device type declares under `operations` ([ADR-036](../decisions/0036-provider-semantic-operations.md)) on the track instrument (slot 0) or a processor insert of a track, group or the master (channel 0). Returns `revision`, `operation` and `results` keyed by the declared result IDs. Never changes the project. An operation with `readsAudio` also requires `audio.analyze`. |
| `devices.values` | `revision channelId slotId offset limit ["filter"]` | Read. The current values of the track instrument (slot 0) or a processor insert, for the parameters whose ID or label contains the filter. Each item has `id`, `label`, `value`, `text`, `unit`, `defaultText` and `source`: `explicit`, `preset` or `default` ([ADR-078](../decisions/0078-readable-device-values.md)). A plug-in answers in its own process: `state` is `pending` until then, and the client repeats the request. `ready` replies add `deviceType`, `total`, `offset` and `nextOffset`. |
| `devices.value-for-text` | `revision channelId slotId "parameter" "text"` | Read. The value that the device shows as a text such as `120 Hz`, `-6 dB` or `Low Cut`. Returns `state` as above, then `parameter`, `value`, the `text` really shown and `argument`, which `devices.set-parameter` and `inserts.set-parameter` take. A text the parameter cannot show returns `invalid` with its range. |
| `presets.list` | `revision offset limit ["type"]` | Read. The user's [device presets](../decisions/0079-device-presets.md), all or those of one device type: `id`, `name`, `deviceType`, `kind`, `createdUnixMs`, `parameters`, `opaqueBytes`, `deviceLoaded`, and `otherBuild` when another version of the plug-in saved it. Apply one with `devices.apply-preset` or `inserts.apply-preset`. |
| `ui.selection.get` | — | Read. `revision`, `trackId`, `clipId`, `sourceId`, `clipIds`, `noteIds` and `truncated`. Lists are capped at 128. Zero means no primary track, clip or source. |
| `project.changes` | `since offset limit` | Read. What changed after revision `since` ([ADR-073](../decisions/0073-solo-is-for-listening.md)): `since`, `revision`, `available`, `changeCount`, `summary` per kind, `changes` (`entity`, `kind`, `change`, `fields` with `before` and `after`, and `omittedFields` beyond 32) and `nextOffset`. `available` is false when KJ no longer holds that revision: read the project again. |
| `transaction.preview` | `baseRevision` plus batch | Write. Returns observed `revision`, `candidateRevision`, `changed` and provisional `created`, `createdSources`, `createdTiming` and `createdAssets` IDs, and the `names` the batch gave ([batch names](project-descriptions.md#names-in-a-batch)). |
| `transaction.commit` | `baseRevision ["step"]` plus batch | Write. The optional `step` (1 to 64 UTF-8 bytes) names the undo step: consecutive commits by one connection with the same name share it. Any other revision change or a new connection closes it. Returns resulting `revision`, `changed`, and `created`, `createdSources`, `createdTiming` and `createdAssets` IDs in allocation order within each namespace. `soloChanged` reports a moved Solo switch, which alone keeps the revision. |
| `project.plan` | `baseRevision` plus `KJ-PLAN 1` and one JSON [description](project-descriptions.md) | Write. Changes nothing. Returns `revision`, `stepCount`, `operations`, `names` and `untouched`. |
| `project.apply` | `baseRevision ["step"]` plus the same document | Write. Commits the plan as one edit. Returns the receipt of a commit, `names` and `operationCount`. |
| `history.undo`, `history.redo` | `baseRevision` | Write. Same receipt as commit with empty allocation lists. Shares history with the GUI. |
| `assets.import` | `baseRevision "path" "name"` | Requires `assets.import` (with `project.write` and `project.read`). Validates the local audio file header without decoding, pins its file handle and prompts the musician in KJ with path, size and format ([ADR-046](../decisions/0046-authorized-audio-asset-import.md)). Returns `state: "pending"` and `importId`. |
| `assets.import-files` | `baseRevision` + `KJ-IMPORT 1` batch | Requires `assets.import`. Same checks and confirmation for 1 to 64 files at once, 2 GiB in total. Returns `state: "pending"`, `importId`, `files` and total `bytes`. Its completed status holds `assets` (one entry per file, in order) with `revision`, `changed` and `createdAssets`. |
| `assets.import-status` | `importId` | Requires `assets.import`. Polls a pending import until `state: "completed"` (returning `assetId`, `name`, `sampleRateHz`, `channels`, `frames`, `digest`, `bytes`, `mediaType`, `revision`, `changed`, `createdAssets`) or an error (`import_denied`, `timeout`, `cancelled`, `conflict`, `format`, `limit`, `io`). |
| `assets.import-cancel` | `importId` | Requires `assets.import`. Cancels a pending import confirmation and releases its pinned file handle. |
| `project.save` | `baseRevision` | Requires `project.save`. Saves the project to its own file. Fails with `destination_required` when `session.describe` reports `saveAsRequired`. Saving again after a lost reply is safe. |
| `project.save-as` | `baseRevision "name"` | Requires `project.save`. Asks the musician to save under the proposed file name, without a path ([ADR-051](../decisions/0051-agent-save-and-export.md)). Returns `state: "pending"`, `requestId`, `fileName`, `path` and `approvalSeconds`. |
| `export.wav` | `baseRevision "name" sampleRateHz full\|ticks\|section [startTick endTick \| "section"] [pcm16\|pcm24\|float32] [dither] [auto\|full\|trim\|cut] [silenceDb] [solo]` | Requires `audio.export`. Same confirmation for a stereo WAV of that revision. The optional words keep this order; `silenceDb` follows `trim`, and `solo` writes only what Solo leaves audible ([ADR-061](../decisions/0061-render-options.md)). |
| `files.status` | `requestId` | The grant that sent the request. `state` is `pending`, `running` (`stage`, `completedFrames`, `totalFrames`) or `completed` (`fileName`, `path`, `revision` and, for an export, `format`, `frameCount`, `durationSeconds`, `trimmedFrames`, `peakDbfs`, `truePeakDbtp`, `integratedLufs`, `clippedSamples`). Otherwise an error: `save_denied`, `export_denied`, `import_denied`, `timeout`, `cancelled`, `conflict`, `busy`, `io` or a render error. |
| `presets.save` | `baseRevision channelId slotId "name"` | Requires `presets.manage` (with `project.read`). Saves the committed state of the instrument (slot 0) or insert to the user's library. Returns the preset. A name that this device already uses fails with `conflict`. |
| `presets.rename`, `presets.remove` | `preset "name"`, `preset` | Requires `presets.manage`. Change the library only, so undo does not cover them. A removed file moves to the `Removed` folder of the library. |
| `presets.export` | `preset "name"` | Requires `presets.manage`. Asks the musician to write the preset to a file of its plug-in's own format under the proposed file name ([ADR-080](../decisions/0080-preset-files.md)). Returns `pending` like `project.save-as`. Follow it with `files.status`. |
| `presets.import` | `"type" "path" "name"` | Requires `presets.manage`. Asks the musician to add the file at an absolute path to the library, for a loaded device type. A completed request reports `preset`. The project does not change. |
| `files.cancel` | `requestId` | The grant that sent the request. Withdraws a pending request or stops a running export before publication. `cancelled` tells whether it did. |

Read pages return `revision`, `items`, `total` and `nextOffset`. Offsets use the order of the current immutable snapshot and begin at zero. `nextOffset` is null at the end. Use `session.describe` first and the same revision for every page. On `conflict`, `error.details.changes` holds the start of `project.changes` for the refused base. Keep what it does not name and refresh the rest. Selection and Solo can change without revision movement. Poll `session.describe` on demand or at a modest rate such as 2 Hz to observe changes. `session` and `unauthorized` errors signal replacement or grant loss respectively. Durable history, files and event subscriptions remain outside this version.

The canonical device mutations use the existing `KJ-EDIT 1` framing. For example, `devices.assign-instrument 1 "vendor.instrument"`, `devices.set-parameter 1 "level" "f:0.5"` and `devices.reset-parameters 1`. Parameter values carry explicit tags `b:`, `i:` or `f:`. Integer choices use their descriptor values. Legacy numeric `tracks.set-instrument` and `instruments.set-parameter` translate into the same canonical commands. Legacy query pages report a null numeric type for a device outside that profile and include its stable `deviceType`.

`session.describe.milliBpm` continues to mean the initial project tempo, also exposed as `initialMilliBpm`. `variableTempo` indicates a map with additional points. Use `transport.status` for the effective tempo at the accepted playhead. Timing queries require `project.read` and mutations require `project.write`. Runtime and render scopes retain their separate requirements.

Preview never advances revision or history. Successful no-ops report `changed: false` and preserve revision and redo. All canonical operations are available through discovery, subject to the live limits and base revision. Commit/undo/redo share a strictly increasing write request-ID sequence per grant. An exact byte-for-byte retry of the latest admitted write returns its retained receipt while the grant is valid. An older ID or a changed payload with the same ID returns `duplicate_request`. Aborted requests prior to admission and schema/authorization rejections do not consume write IDs. Other admitted write failures retain their receipt. There is no persisted replay ledger. On a lost response after revocation or restart, read the current session and decide what to submit.

## Response envelope

```json
{"protocol":1,"id":"42","ok":true,"result":{"revision":"7","changed":true,"created":["12"]}}
{"protocol":1,"id":"43","ok":false,"error":{"code":"conflict","message":"Working revision changed"}}
```

Request IDs, revisions and entity IDs in JSON are decimal strings. The response ID is null if it could not be decoded. Accept responses by ID and code. Error messages are for display. While the desktop opens a project and its plug-ins, every request gets `busy`. Canonical codes include `format`, `version`, `invalid`, `missing`, `limit`, `conflict` and `history`. Gateway codes add `method`, `session`, `pending`, `unauthorized`, `permission`, `busy`, `duplicate_request`, `timeout` and `internal`. I/O failure or an incomplete frame may close the connection without a response.

The additive [audio extension](render-analysis.md#live-methods) is advertised by `audioVersion: 1` in hello. It defines separate render/analysis permissions and asynchronous submission sequencing within the existing framing and mailbox.

## History version 1

`session.hello` and API discovery advertise `historyVersion: 1`. The [operation contract](../specifications/08-version-control.md#live-musical-history-v1) defines grants, results and failure behavior. Header suffixes after the ticket follow these forms.

```text
history.discover
history.invoke ACTION BASE [TOKEN] [FIELDS...]
history.snapshot PAGE_METHOD CHECKPOINT BASE [PARENT] OFFSET LIMIT
render.submit checkpoint-revision-stereo BASE HZ full CHECKPOINT
render.submit checkpoint-candidate-stereo BASE HZ ticks START END CHECKPOINT
```

Use the ordinary method position for the first word. Only context omits TOKEN on invoke. Supply quoted names in discovery order. Mutations use the ordinary write replay window. Snapshot accepts project page methods, excluding the local plug-in inventory. Omit `-stereo` for reference mono. Candidate headers require a following KJ-EDIT batch. A lost replacement receipt can mean the session already ended. Re-pair and inspect before attempting any further write.
