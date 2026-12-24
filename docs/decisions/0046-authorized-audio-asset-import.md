# ADR-046 Authorized audio asset import

Status: proposed (issue #71). [ADR-069](0069-allow-all-in-this-session.md) lets the musician waive the per-request confirmation for one connected client.

## Context

Agents connected through the local live session and `kj-mcp` can list, rename and remove audio assets (`assets.list`, `assets.rename`, `assets.remove`) and bind them to a Sampler (`devices.bind-audio`), but cannot admit a new audio file into the project. Starting from an empty project, an agent has no way to give the Sampler audio to play without resorting to desktop UI automation, which requires broader host authority and bypasses KJ's explicit API and audit boundary.

At the same time, [the security model](../specifications/16-security-model.md) requires that local filesystem authority stay in the desktop under explicit musician control. The MCP worker (`kj-mcp`) must remain a thin translator over the local pipe with no filesystem, network or directory-listing authority ([ADR-045](0045-native-mcp-worker.md)).

## Decision

Add a dedicated live permission scope `assets.import` and a live import operation (`assets.import` with status polling and cancellation) backed by per-request desktop confirmation, pinned file handles and the existing ASSET-001 validation and storage path.

### Scope and authorization

- Add `assets.import` to the live scope table (`scope_names` in `modules/ui/core/LiveMethods.hpp`).
- `assets.import` requires `project.write` (which itself requires `project.read`). Requesting `assets.import` without `project.write` fails with `invalid`.
- No existing scope and no legacy pairing (`session.request`) implies `assets.import`. The musician must grant it explicitly in the Session consent dialog.

### Accepted inputs and validation

`assets.import` accepts a `baseRevision`, an absolute local file `path` (UTF-8 string, max 512 bytes) and a logical asset `name`.

Before any confirmation dialog is shown and before any audio body is read or decoded, the desktop validates:

1. **Path syntax**: non-empty, no control characters, no URL schemes (`://` or `file:`), no globbing wildcards (`*`, `?`), no `.` or `..` components before normalization, absolute local path only (no relative paths, no Windows UNC `\\server\share`, no device prefixes `\\.\` / `\\?\`, no alternate data streams `:`, no trailing dot or space, local drive only).
2. **File type and links**: parent directories are traversed without following links (`O_NOFOLLOW | O_DIRECTORY` on POSIX; `FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS` without delete sharing on Windows). The target file is opened without following symlinks or reparse points (`O_NOFOLLOW | O_NONBLOCK` on POSIX; `FILE_FLAG_OPEN_REPARSE_POINT` with `FILE_SHARE_READ` only on Windows). Directories, symlinks, junctions, FIFOs, sockets, device nodes and multi-link hard-link aliases are rejected.
3. **Size bounds**: empty files fail with `format`; files larger than `max_audio_asset_bytes` (2 GiB) fail with `limit` before reading.
4. **Header format check**: only up to 64 header bytes are peeked from the opened handle to verify a supported audio container before prompting — RIFF/WAVE in core/headless, plus FLAC, MP3, Ogg Vorbis and AIFF on the desktop (matching [ADR-026](0026-desktop-audio-import.md)). Non-audio files fail immediately with `format` without displaying a prompt or reading the file body.

### Per-request confirmation and TOCTOU defense

- At most one audio import confirmation may be pending across the live session (`busy` otherwise), with a five-minute expiry window (60 seconds before #96).
- After pre-validation succeeds, the desktop keeps the opened read-only `LocalMediaFile` handle pinned inside the pending import state and presents a confirmation dialog to the musician showing the client label and PID, the absolute file path, the exact file size, the detected format and the requested asset name, with **Allow** and **Deny** actions.
- **TOCTOU mitigation**: on Windows the pinned handle is opened with `FILE_SHARE_READ` only (no write or delete sharing), preventing modification, truncation or replacement while confirmation is pending. On POSIX the pinned file descriptor refers to the same inode throughout and `read_all()` re-verifies `fstat` regularity and exact size plus zero trailing bytes. When the musician clicks **Allow**, KJ reads and decodes from that exact pinned handle, never re-opening by path.
- On **Deny**, timeout, cancellation, grant revocation, disconnect or project replacement, the pinned handle is closed immediately without reading the body, the project remains unchanged, and the client receives a clear error (`import_denied`, `timeout` or `cancelled`) without invalidating the session grant.
- On **Allow**, if the project's working revision moved while waiting for confirmation, the import fails atomically with `conflict` and leaves the project unchanged. Otherwise KJ decodes through `StagedAudioImport::admit` (reusing `AssetMedia` / `audio_import::convert`, SHA-256 digesting, ASSET-001 limits and the 2 GiB retained memory budget) and commits `AdmitAudioAsset` through `WorkspaceState::commit_result`, creating one normal undoable revision.

### Live protocol, MCP worker and headless parity

- Live protocol 1 adds `assets.import` (`baseRevision "path" "name"`), `assets.import-status` (`importId`) and `assets.import-cancel` (`importId`), all requiring `assets.import`. Splitting submission from status polling keeps every pipe exchange well within the protocol's 2-second I/O and 5-second mailbox deadlines and prevents a confirmation dialog from blocking the single-instance pipe.
- The Go MCP worker `kj-mcp` exposes one tool, `kj_assets_import`, derived from discovery. The worker only passes the UTF-8 path string and asset name over the pipe; it never accesses the filesystem, lists directories, globs or fetches URLs. While the desktop reports `pending`, `kj_assets_import` polls `assets.import-status` until completion, denial, timeout or error, and sends a best-effort `assets.import-cancel` if the MCP tool call is cancelled.
- On completion, `assets.import` / `kj_assets_import` returns `assetId`, `name`, `sampleRateHz`, `channels`, `frames`, `digest`, `bytes`, `revision`, `changed` and `createdAssets`, allowing the next transaction to bind the asset with `devices.bind-audio`.
- Headless `kj-headless import-audio PROJECT WAV NAME [--report]` reuses `StagedAudioImport` and `AdmitAudioAsset` and, with `--report`, emits the same JSON metadata receipt.

### Several files in one request

Amendment for [#118](https://github.com/gabrielezed/kj-daw/issues/118). `assets.import-files` takes a `baseRevision` followed by a `KJ-IMPORT 1` batch of 1 to 64 `"path" "name"` records, under the same `assets.import` scope and the single pending-confirmation slot. Every file passes the same pre-validation and stays pinned from then on, and together they may not exceed 2 GiB. The dialog lists every path, size, format and name with the total, and one answer covers them all. After approval KJ decodes one file per message-loop turn, so status polling stays responsive, then commits every asset as one revision and one undo step. Any refused file imports nothing: the error names it in the message and in `details` (`file`, the zero-based position, and `path`). MCP exposes it as `kj_assets_import_files`.

### Why not a raw `KJ-EDIT` batch command?

Ordinary `KJ-EDIT 1` commands run under `project.write` in both `transaction.preview` and `transaction.commit` without per-file confirmation and must stay pure with respect to the local filesystem. Keeping file admission behind the `assets.import` scope and per-file confirmation preserves the security boundary while still sharing `AdmitAudioAsset`, shared undo/redo, durable companion storage and media verification.

### Deferred follow-up

A bounded in-band upload (base64 WAV bytes within the live request limit, behind the same `assets.import` scope and confirmation) for agents without a shared filesystem is tracked as a separate follow-up backlog row (`ASSET-003`).

## Consequences

- Agents with an explicit `assets.import` grant can import local audio files and play them through a Sampler with zero GUI automation, while the musician reviews every file path, size and format before decoding.
- Undo removes the imported asset from the manifest; save, reopen and media verification persist and verify its SHA-256 object in `.kj-assets`.
- The MCP tool count increases by one (`kj_assets_import`), generated automatically from live discovery.
