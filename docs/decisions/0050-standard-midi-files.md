# ADR-050 | Standard MIDI File import and export

Status: proposed for `MIDI-004` (headless notes, tempo and meter). Extends [ADR-014](0014-project-timing-maps.md) and [ADR-043](0043-continuous-tempo-ramps.md).

**Context.** KJ projects store MIDI notes, stepped/ramped tempos and time signatures at 960 ticks per quarter note (`ticks_per_quarter`), but have no Standard MIDI File (`.mid`) exchange. Moving musical material to and from other DAWs requires a byte-oriented SMF parser and writer with no UI or provider dependencies, strict untrusted-input bounds, explicit reporting of unsupported events, and import built solely from existing KJ session commands.

**Decision.** Add a pure byte parser and writer in `modules/api/include/kj/midi_file.hpp` and `modules/api/midi_file.cpp`, exposed through `kj-headless import-midi` and `kj-headless export-midi`.

- **Supported formats and timing.**
  - **Import** accepts SMF format 0 (single track) and format 1 (multi-track) with PPQ division (`1..32767`). Format 2 and SMPTE time division (bit 15 set) are rejected with `ErrorCode::format`.
  - **Export** writes SMF format 1 at 960 PPQ (`0x03C0`), with a conductor track (track 0: project name, tempo map, meter map) and one track per KJ track containing all notes from its clips and pattern placements (channel 0, Note-Off before Note-On at equal ticks). Existing output files are never overwritten (`ErrorCode::conflict`).
- **Track and channel mapping.**
  - **Format 0:** notes are partitioned by MIDI channel (`0..15`). Each channel containing at least one note becomes one KJ track with one `MidiSource` and one `MidiClip` placement starting at tick 0 and spanning `max(start + duration)`.
  - **Format 1:** each SMF track containing at least one note becomes one KJ track with one `MidiSource` and one `MidiClip` placement starting at tick 0 and spanning `max(start + duration)`. Pure conductor/metadata tracks without notes do not create empty KJ tracks.
  - SMF track names (`0x03`) are sanitized to satisfy `valid_name()` (valid UTF-8, no control characters, at most 160 bytes) with a deterministic fallback (`Track N` or `MIDI Ch N`).
- **Tick conversion.** Any positive PPQ (including values that do not divide 960) converts to KJ ticks with overflow-safe half-up integer rounding: `q = smf_tick / ppq`, `r = smf_tick % ppq`, `kj_tick = q * 960 + (r * 960 + ppq / 2) / ppq`, rejecting values above `max_tick`.
- **Tempo and meter rounding and limits.**
  - Tempo meta events (`0x51`) convert via `milli_bpm = (60'000'000'000 + us / 2) / us` on import and `us = (60'000'000'000 + milli_bpm / 2) / milli_bpm` on export (adjusted upward by 1 us if rounding would map `max_tempo` back above 999 BPM). Tempos outside KJ's `10..999` BPM range (`min_tempo..max_tempo`) are rejected (`ErrorCode::invalid`).
  - Time signature meta events (`0x58`) require numerator `1..32`, denominator power of two in `1..32` (`dd <= 5`), and bar-boundary alignment against the preceding meter; out-of-range or off-boundary meters are rejected (`ErrorCode::invalid`).
  - Multiple tempo or meter events landing on the same KJ tick collapse with last-event-wins semantics.
  - **Continuous tempo ramps on export:** refused with `ErrorCode::invalid` naming the ramp tick (`point.ramp && next.milli_bpm != point.milli_bpm`), because SMF has no continuous tempo ramp event.
- **Note pairing and MIDI edge cases.**
  - Running status is supported across channel voice messages and cancelled by Meta (`0xFF`) and SysEx (`0xF0`/`0xF7`) events.
  - Note-On with velocity 0 acts as Note-Off.
  - Overlapping notes of the same `(channel, pitch)` pair in FIFO order.
  - Notes without a Note-Off are closed at `max(start + 1, track_end_tick)` and counted in `unterminatedNotesClosed`.
  - Zero-length notes (either identical SMF ticks or collapsing under PPQ rounding) are clamped to duration 1 tick and counted in `zeroLengthNotesClamped`.
- **Untrusted-input bounds.** The parser checks every read against chunk and buffer boundaries and bounds file size (`16 MiB`), track count (`256`), total events (`500,000`), total notes (`max_entities`), and variable-length quantities (at most 4 bytes, `<= 0x0FFFFFFF`).
- **Command-only import and reporting.** `import_midi_file` mutates a `Session` strictly through existing commands (`RemoveTempoPoint`, `SetTempoRamp`, `EditTempoPoint`, `AddTempoPoint`, `RemoveMeterPoint`, `EditMeterPoint`, `AddMeterPoint`, `AddTrack`, `AddClip`, `AddSourceNotes`), splitting note insertions across multiple commits of at most `max_bulk_notes` (8,192) notes and saving once at the end. Any failure writes nothing. Nothing is dropped silently: `MidiImportReport` counts imported tracks, notes, tempos, meters, commits, clamped zero-length notes, closed unterminated notes, and dropped events by kind (`controllers`, `pitchBend`, `programChanges`, `aftertouch`, `sysex`, `otherMeta`).

**Alternatives.**

1. **Approximate continuous tempo ramps with stepped SMF tempo events on export.** Rejected because sampling density (per beat, per 16th, or adaptive) is inherently lossy, can exceed `max_timing_points` on re-import, and silently alters timing semantics without an explicit user choice. Refusal keeps export lossless for all representable timing maps; an explicit approximation mode can be added later if needed.
2. **Construct `Project` directly during import instead of using `Session` commands.** Rejected because bypassing commands violates the full API coverage and transaction validation invariants; reusing `AddTrack`, `AddClip`, `AddSourceNotes` and timing commands guarantees identical validation and undo semantics.

**Consequences.** No persistent project format fields change. Headless CLI users can round-trip notes, stepped tempos and meters losslessly between KJ and external DAWs, and inspect exact drop counts with `--report`. Controllers, pitch bend, desktop menus, and live/MCP MIDI import (which requires a file-access authority decision parallel to [ADR-046](0046-authorized-audio-asset-import.md)) remain deferred in `MIDI-004`.

**Reconsider** when KJ adds native MIDI CC / pitch-bend lanes (so those events are imported rather than reported as dropped), or when users request opt-in stepped tempo-ramp approximation on SMF export.
