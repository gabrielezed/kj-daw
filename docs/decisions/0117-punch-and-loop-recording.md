# ADR-117 | Punch and loop recording

Status: proposed, implemented for #197 (AUDIO-007). Extends [ADR-101](0101-recording-with-low-latency.md) and uses the takes of [ADR-034](0034-item-takes.md) and the count-in of [ADR-106](0106-midi-recording.md).

**Context.** A musician who repeats a phrase needs both hands on the instrument. KJ must know where the new take goes, and must keep every try.

**Decision.**

- **The time selection is the range.** Punch and loop use the selection of the arrangement ruler, which already exists for editing. There is no second pair of markers. While a mode is on, the ruler shows the selection in red.
- **Punch.** Playback starts at the playhead when it lies before the range, otherwise one bar before the range. Recording ends by itself one second after the range. The item fills the range exactly. The second on each side stays in the recording, so the edges can move later.
- **Loop.** Playback repeats the range without a gap, and one file records all passes. A pass is not a copy: the item holds up to 16 takes, each with its own place in that one recording. The newest 16 are kept in the item, and the whole recording stays in the project. The last pass that was played to its end is active.
- **The pass that was interrupted.** When it lasted at least one second, or half of a shorter loop, silence completes it and it becomes a take that is not active. A shorter one usually means that Stop came a little late, and it makes no take.
- **What is replaced is silent.** During the take, playback uses a version of the project where the items under the range on the armed tracks are split and muted. The commit makes the same edits, so the musician hears during the take what the project will hold. Nothing is removed.
- **Edges.** The new item and the ends that were cut fade over one millisecond. This prevents a click and leaves an attack on the first beat alone.
- **Placement.** The delay of ADR-101 applies to the recording as a whole. A loop runs on in the input while it wraps in the output, so pass `k` begins at the delay plus `k` times the length, with plug-in compensation included.
- **Afterwards** the playhead returns to where the take started, so Play or R tries again.

Modes and count-in last until KJ closes. They belong to this computer and not to the project.

**Consequences.** Instruments and effects start fresh at each wrap, as they do in a pattern loop, so a reverb tail does not cross it. A loop needs half a second or more. Edits of the arrangement during a take are heard after it. These modes apply to audio. MIDI takes keep the rules of ADR-106.

**Evidence.** `tests/unit/recording.cpp`, `tests/desktop/RecordingVerification.cpp` and [the verification record](../verification/recording.md).
