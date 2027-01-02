# ADR-154 | Align a track in time without changing the project format

Status: proposed, MIX-013 (#332).

**Context.** The phase analysis of [ADR-153](0153-phase-analysis.md) measures how much later one track sounds than
another. Moving an item on the tick grid is too coarse: at 120 BPM one tick is 25 frames at 48 kHz. A new field in the
project format could hold a sub-tick delay, but the next format numbers belong to other work and no reader of format 40
needs one. The operation must align a whole track in time, preserve what is anchored to the source, be atomic and
previewable, and refuse what it cannot place without silently cutting audible material. Review found that the first
version always changed the start tick for a fallback and treated every dropped edge above -80 dBFS as a refusal,
including ordinary noise floors and quiet tails.

**Decision.**

- **Operation `tracks.align-phase`.** Fields: `track`, `reference`, `startTick`, `endTick`, `shiftFrames:i32`. A positive
  `shiftFrames` moves the sound later in time, a negative value earlier, counted at the recordings' sample rate. The
  panel and an agent get it from `heardDelayFrames` of the phase analysis and pass `-round(heardDelayFrames)` for the
  track that is later. `reference` must name another existing track. Every item of `track` that overlaps the tick range
  is aligned; the operation refuses when the range has no items, when items have different sample rates, when any item
  is stretched, pitched or reversed, or when more than the bounded number of items would change.
- **Candidate start ticks, chosen globally.** For each item the ideal start frame is its old start frame plus
  `shiftFrames`. The operation takes the floor and ceiling ticks of that frame (clamped to tick 0 and the last start
  tick) and forms the union of the candidate tick deltas for all items in the range. Every candidate is evaluated for
  all items together. A candidate is valid only when every item stays inside the project, its source window and all
  takes stay inside their recordings, its fades fit, its snap point stays inside the new window, cuts stay contiguous
  and fades/overlaps between moved items keep their lengths. Valid candidates are ordered by total lost frames first and
  then by the smallest absolute tick delta (earlier tick before later on a tie). The first candidate in that order whose
  dropped material is quiet enough is applied.
- **No format change, two window rules.** The source window moves; `start`, `offset`, `frames`, `snap` and the takes
  carry the result, while `stretch`, `pitch`, `gain` and `mute` stay. For an isolated item (`fixedFrames` false), when
  the chosen tick would need a later source window (`offsetDelta > 0`, `offsetDelta = tickFrameDelta - shiftFrames`) the
  start frames are dropped and `frames` shrinks so the content lands on the requested frame; when
  `offsetDelta < 0` the source window moves earlier in the recording and the old end frames are dropped (`frames` stays,
  so the played end follows the shortened source window). Grouped items, overlapping/crossfading items and contiguous
  cuts of one recording use fixed frame counts: `frames` stays and the source window is extended or shifted within the
  recording, keeping overlap and crossfade lengths and chain continuity; a candidate that would change an overlap length
  is refused. Items cut from one recording and still contiguous must all be in the range, and an item that overlaps or
  crossfades with an item outside the range is refused. An item in a non-zero item group is refused unless every item of
  that group is on the moved track inside the range. Alternate takes each change their own `offset` by the same
  `offsetDelta`.
- **Anchored things follow the source.** `snap` changes by `-offsetDelta`, so the accent stays on the same source frame;
  when it would fall outside the new window the operation refuses (0, no snap point, stays 0). Fades keep their lengths
  at the item's timeline ends.
- **Dropped edge material is allowed only when it is quiet.** When a candidate drops frames at the start
  (`offsetDelta > 0`) or the end (`offsetDelta < 0`) of an item, the operation reads those frames of every take
  (active and inactive) and every channel. Frames carried by a contiguous cut that moves with it are neither lost nor
  checked. The candidate is accepted only when the highest absolute sample across all dropped edges is at most
  `align_loss_peak_limit_dbfs` (-40 dBFS). If no valid candidate passes because every one cuts louder material, the
  command refuses naming the start or end, the measured peak and the limit; missing audio refuses because the edge
  cannot be checked. The chosen candidate reports the number of regions, lost start and end frames and the peak dBFS
  (floored at -120) in `AlignTrackPhaseReport` on `EditResult.alignments`, the API receipt and the live receipt so a
  preview or agent can state the cost before applying it.
- **Preview, undo and panel.** It is an ordinary registered operation in `commands`: `transaction.preview` and Candidate
  show the changed project without committing, commit is failure-atomic, one undo step restores the exact previous
  project, and it shares the desktop history, live protocol, scripts and MCP with every other edit. It needs
  `project.write`. The desktop Phase panel offers Align only for a clear pair with a non-zero delay, in the chosen
  reference direction. When a pair has several clear measurements it offers one-click alignment only when they agree
  on one shift and cover every target item in the analyzed range; otherwise it explains why and changes nothing. The
  panel shows the lost frames and peak before the press, and its Preview button plays the previewed candidate through
  `Transport::audition_project` without touching the open project.
- **Rate and tempo.** The math is done in project frames at the recordings' sample rate with the tempo map's
  `TempoIndex`; the final rounding at another playback rate and with tempo ramps stays within one frame (tested with
  44.1 kHz files in 48 kHz playback and under a ramp). A tempo map is never modified.

**Alternatives.** A per-item sub-tick delay field would preserve every edge but change the format and every reader and
writer. Moving only item start ticks cannot reach one frame. Trimming silently or resampling the files would alter the
recordings. Refusing the impossible cases keeps undo and the audio store intact.

**Consequences.** Aligning an isolated item may move its start by one whole tick and trim or extend its source window
by up to one tick, dropping only material whose peak is at or below -40 dBFS; fixed-frame items keep their lengths and
overlap, at the cost of extending into unused recording material or refusing. A track whose whole recording fills its
asset from frame zero can still move later by trimming quiet padded heads, but an attack on the dropped edge is
refused with its measured peak and the limit.

**Evidence.** `tests/unit/align_phase.cpp`, `tests/unit/align_review.cpp` (whole files, trimmed items, takes, cuts,
crossfades, stereo edges, 44.1 kHz, tempo ramps and candidate preference), the desktop phase follow-up verification,
and the headless phase workflow.
