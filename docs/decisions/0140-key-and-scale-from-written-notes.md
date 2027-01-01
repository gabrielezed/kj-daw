# ADR-140: Key and scale from written notes

- **Status:** Proposed
- **Date:** 2026-12-31
- **Issues:** #264 (point 1), #226 (point 3)

## Context

`kj_signal` already ranks 24 major and minor keys with an `ambiguous` flag, locates key changes (`key_spans`), and fits major/modal and harmonic-minor scales (`fit_sample_scales`), but only from recorded audio (`detect_sample_keys`, ADR-062, ADR-063). To answer what key a section, tick range, or group of written tracks is in without paging through every note or guessing from a rendered mix alone, the same musical weighing needs to work directly on written notes.

Previously `kj_api` did not link `kj_signal` (enforced by `cmake/ExtensionBoundaries.cmake`).

## Decision

1. **Module link:** `kj_api` links `kj_signal` directly (`kj_signal` depends only on `kj_foundation`). `cmake/ExtensionBoundaries.cmake` and `docs/agents/architecture.md` record this link.
2. **Shared weighing in `kj_signal`:** `analyze_notes_key(std::span<const TimedNote>, double range_end_seconds)` in `modules/signal/sample_key.cpp` converts timed heard notes into `Moment` slices (single-note moments for monophonic lines; sweep-line chord slices for polyphonic material) and shares `weigh`, `ranked`, `close`, `key_spans`, and `fit_sample_scales` with audio key detection.
   - Audio analysis (`sample::keys`) keeps its default `cap_length = true` (`longest_note = 1` s), leaving all audio results and `docs/verification/sample-analysis.md` numbers unchanged.
   - Written notes pass `cap_length = false` so that moving a range edge through a sustained note monotonically changes only that note's duration weight.
   - Few notes (< 4 notes or < 4 distinct pitch classes), close top-2 scores, or multiple detected key sections (`sections.size() > 1`) set `ambiguous = true`.
3. **Track inclusion and heard pitch (`kj_api`):** `analyze_project_notes_key` and the read-only `notes_key` query (`tracks.notes-key` in live/MCP, `kj-headless query PROJECT notes_key`, `kj.query.notes_key` in Lua) resolve heard pitches via `InstrumentProvider::pitch_mapping` (with `written_pitch` fallback) using a per-track cache (`TrackPitchMapCache`) so multi-section reads analyze each instrument once.
   - **Muted tracks** are excluded (`Track is muted`). **Solo** is a listening state and is ignored.
   - **Audio-only tracks**, instruments without a fixed pitch mapping (including Drum), and mappings with `follows_keyboard == false` are excluded with their reason.
   - **Uncertain mappings** (`PitchMapping::uncertain`) are excluded by default, and included when the caller explicitly names the track in `tracks`.
   - Only active variant tracks (`project.tracks`) are counted. Both clips and pattern placements count, each occurrence as often as it plays, clipped to `[start, end)`.
   - When any counted track reads bound audio (e.g. Sampler), the live gateway requires `audio.analyze`, matching `notes_outside_key`.
4. **Separation from sound estimates:** Task 3 (#226 point 3) will present `notes_key` results alongside `detect_sample_keys` on rendered audio as two separate answers, never blended.

## Alternatives considered

- **Duplicating key profiles in `kj_api`:** Rejected; diverges from `kj_signal` and duplicates Temperley profiles, Viterbi key-change segmentation, and scale fitting.
- **Placing `notes_key` in `kj_audio`:** Rejected; written-note key analysis is a pure project/model read that belongs in `kj_api` alongside `notes_outside_key` and Lua project queries.

## Consequences

- `kj_api` gains a direct dependency on `kj_signal` (still depending only on `kj_foundation`).
- Existing audio key analysis is byte-for-byte unchanged.
- All clients (CLI, Lua scripts, live session, MCP) share one read-only `notes_key` query.
