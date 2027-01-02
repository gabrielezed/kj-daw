# ADR-154 | Align a track in time without changing the project format

Status: proposed, MIX-013 (#332), stage 4.

**Context.** The phase analysis of [ADR-153](0153-phase-analysis.md) measures how much later one track sounds than
another. Moving an item on the tick grid is too coarse: at 120 BPM one tick is 25 frames at 48 kHz. A new field in the
project format could hold a sub-tick delay, but the next format numbers belong to other work and no reader of format 40
needs one. The operation must align a whole track, preserve what is anchored to the source, be atomic and previewable,
and refuse what it cannot place.

**Decision.**

- **Operation `tracks.align-phase`.** Fields: `track`, `reference`, `startTick`, `endTick`, `shiftFrames:i32`. A positive
  `shiftFrames` moves the sound later in time, a negative value earlier, counted at the recordings' sample rate. The
  panel and an agent get it from `heardDelayFrames` of the phase analysis and pass `-round(heardDelayFrames)` for the
  track that is later. `reference` must name another existing track. Every item of `track` that overlaps the tick range
  is aligned; the operation refuses when the range has no items, when items have different sample rates, when any item
  is stretched, pitched or reversed, or when more than the bounded number of items would change.
- **No format change.** The source window moves. With the item start tick fixed, changing `offset` by `-shiftFrames`
  moves the content later for a smaller offset and earlier for a larger one. `frames`, `stretch`, `pitch`, `gain` and
  `mute` stay. If no recording has enough material for that delta, the start moves by whole ticks (later for a positive
  shift, earlier for a negative one) until every take fits, and `offset` changes by `tickFrameDelta - shiftFrames`.
  The content then lands on the same frame. The item end follows its start (`frames` stays); the cost is less than one
  tick of the window edge that is dropped.
- **Anchored things follow the source.** `snap` changes by `-offsetDelta`, so the accent stays on the same source frame;
  when it would fall outside the new window the operation refuses (0, no snap point, stays 0). Fades keep their lengths
  at the item's timeline ends. `frames` and the played end stay, so no fade or crossfade length changes. Items cut from
  one recording and still contiguous are treated as one chain: either all are in the range and all keep their offsets
  contiguous and their start frames contiguous, or the operation refuses. An item that overlaps or crossfades with an
  item outside the range is refused. Alternate takes each change their own `offset` by the same `offsetDelta`; if any
  take would leave its asset bounds the operation refuses. An item in a non-zero item group is refused unless every
  item of that group is on the moved track inside the range, because grouped items move together elsewhere.
- **Edges are checked, not lost silently.** When the new window drops frames at the start (`offsetDelta > 0`) or at the
  end (`offsetDelta < 0`) of a take, the operation reads those frames of every take (including the active one) and
  refuses if any sample exceeds -80 dBFS, naming the start or end and the reason. Frames carried by a contiguous cut
  that moves with it are not lost and are not checked. Missing audio also refuses because the edge cannot be checked.
- **Preview and undo.** It is an ordinary registered operation in `commands`: `transaction.preview` and Candidate show
  the changed project without committing, commit is failure-atomic, one undo step restores the exact previous project,
  and it shares the desktop history, live protocol, scripts and MCP with every other edit. It needs `project.write`.
- **Rate and tempo.** The math is done in project frames at the recordings' sample rate with the tempo map's
  `TempoIndex`; the final rounding at another playback rate and with tempo ramps stays within one frame (tested with
  44.1 kHz files in 48 kHz playback). A tempo map is never modified.

**Alternatives.** A per-item sub-tick delay field would preserve every edge but change the format and every reader and
writer. Moving only item start ticks cannot reach one frame. Trimming silently or resampling the files would alter the
recordings. Refusing the impossible cases keeps undo and the audio store intact.

**Consequences.** Aligning may move an item start by whole ticks and shift its source window by up to one tick, so
crossfades and cuts inside the range are preserved by the same tick move and edge samples in that window are required
to be silent. A track whose whole recording fills its asset from frame zero cannot be moved later without first
trimming or choosing a range with material around the edit.

**Evidence.** `tests/unit/align_phase.cpp`, the desktop phase verification, and the headless phase workflow.
