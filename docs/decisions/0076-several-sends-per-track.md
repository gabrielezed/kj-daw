# ADR-076 | Several sends per track

Status: proposed and implemented for [#153](https://github.com/gabrielezed/kj-daw/issues/153). Supersedes the single post-fader send of [ADR-024](0024-serial-routing.md). Its bounds, order of summation and loop rules stay.

**Context.** A track had one send after the fader. Feeding a reverb and a delay at different levels needed a second track with the same material.

**Decision.**

- A track holds up to eight sends. Each has a stable ID from the shared entity allocator, a destination group, a level, a tap and a switch. A group receives at most one send from a track, so a pair of track and group names a send without its ID.
- The tap is after the inserts. **Post** follows the fader, its automation and pan, as before. **Pre** ignores all three. At a fader of 0 dB in the centre both sound the same. Mute and the solo of another track silence both: a muted track is silent everywhere in the mix. Effects that must hear a muted track use a sidechain key ([ADR-055](0055-sidechain-keys.md)).
- A switched-off send is a level of silence. It keeps its edge, so its delay compensation, its tail and the loop check do not change with the switch, and switching ramps like a fader.
- Every send is an edge with its own compensation delay under [ADR-031](0031-serial-compensation-proposal.md).
- `routing.add-send`, `routing.remove-send`, `routing.set-send-gain`, `routing.set-send-destination`, `routing.set-send-pre` and `routing.set-send-enabled` edit sends by ID.
- `routing.send` stays for older clients. It sets the level of the send to the given group, adds the first send, moves the only one, or removes it with destination 0. On a track with several sends and none to that group it is refused, because it cannot say which send it means. Reads keep `send` and `sendGain` for the first send beside the complete `sends`.
- Project format 24 stores `send ID DESTINATION GAIN PRE ENABLED` records after `route OUTPUT`. A format 23 send becomes one enabled Post send with a new ID. A stored level without a destination was never heard and is dropped.
- Comparison and combination name a send by track and group, because the IDs of migrated sends can differ between two copies of a project. Descriptions take `sends` with entries matched by group. Those not listed stay.

**Alternatives.** Sends on groups need a rule for feedback between groups and wait for their own decision. Several sends to one group add nothing that one level cannot say. A Pre tap that ignores mute, as on some consoles, keeps a reverb sounding after its track is muted.

**Consequences.** An earlier KJ refuses format 24. With one send the mix adds the same numbers in the same order, so an older project renders the same file. Each open send costs one more pass over the block of its track.

**Reconsider** for automation of the send level, which needs a lane that names a send (ROUTE-003), and for sends on groups.
