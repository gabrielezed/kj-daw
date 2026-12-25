# ADR-087 A pattern loops at the tempo where it is used

Status: implemented for [issue #189](https://github.com/gabrielezed/kj-daw/issues/189), owner listening open. Holding the tempo on a ramp is the proposal of the issue and awaits the owner's confirmation.

## Context

Loop Pattern played from project tick zero with the tempo map found there. In a song that moves from 70 to 140 BPM, a pattern written for the second part looped at half speed.

## Decision

A loop holds one tempo and one meter. `pattern_loop_tempo` in the audio module chooses the place they are read from:

1. the arrangement playhead, if it lies inside a placement of the pattern;
2. otherwise the start of the first placement;
3. otherwise the start of the project.

If the tempo at that place belongs to a ramp, the loop holds the tempo at the start of the placement instead of repeating the ramp at every pass. The playhead counts as it stood when the loop began, so a restart keeps the same place. Edits to the tempo map or to the placements while the loop plays are followed.

The loop prepares its schedule with a constant tempo and meter. Synchronized devices, the bar display, `elapsedMillis` and `musicalPosition` therefore agree. The step grid and Piano Roll keep the initial meter, because they edit the pattern and not one use of it.

A tempo chosen for listening replaces the one from the song. It belongs to the running loop: it survives a restart, ends with Stop, and never touches the project, its undo or a render. `transport.loop-pattern` takes it as the optional `milliBpm`. For the pattern that already loops it takes over at the current place, and 0 follows the song again. The desktop controls call the same transport function. `transport.status` reports the tempo in `milliBpm` and its origin in `loopTempoSource`.

## Consequences

Changing the tempo replaces the schedule, as a tempo edit does, so sounding notes and effect tails restart. A loop no longer previews tempo changes inside a pattern; play the arrangement to hear them.
