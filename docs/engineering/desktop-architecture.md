# Desktop architecture and playback foundation

## Desktop composition

`apps/desktop/main.cpp` owns the native JUCE window, process mode and preferences. Workspace owns layout, file dialogs, common actions, export jobs and a single session controller. Arrangement and PianoRoll paint viewport data and keep transient gestures. Inspector edits through the same command variants. Selection uses typed IDs and gets reconciled against each immutable snapshot. Model, commands, persistence and offline audio do not link JUCE.

The session controller stores a saved snapshot and compares musical content to report dirty state. The allocator watermark still follows the saved document format and survives undo. Project changes replace the session and clear workspace selection. Unsaved changes offer Save, Discard and Cancel. WAV export snapshots the current project, renders on a joined worker and reports completion on the message thread. This export supports mono PCM16 at 48 kHz with the existing offline duration/work limits.

The Windows Session menu enables an optional [local access gateway](live-protocol.md). The message thread dispatches external edits through the same workspace and publication path as editor actions.

Timeline mapping is common to ruler, painted data, scrolling and hit tests. Arrangement only paints visible track rows and horizontal intersections. Note and velocity data use one painted surface; there are no per-note widgets or subdivisions. Piano roll scans the selected clip per paint, so larger single-clip density and repaint profiling remain follow-up gates. Future browser and mixer can be additional sibling panes, with one shared selection and action scope.

## Live playback

The workspace and Windows live gateway share [one runtime controller](live-transport.md). Its atomic transport word binds the position update to a control generation so an old callback cannot undo a seek or stop. Plan publication and reclamation remain on the control thread.

`kj_audio` owns the replaceable synthesis and scheduling logic independently of JUCE. The desktop control thread converts immutable snapshots to sorted sample-range voices at the current device rate, bounds the schedule to 262,144 sounding occurrences and 64 concurrent voices, and publishes a plan pointer. The plan follows the source revision. The callback reads only the published plan. Publication uses a sequence stamp and an atomic hazard pointer. The callback protects and rechecks the pointer before reading it. Control retires superseded plans and reclaims them after the callback releases the hazard. A publication race can yield a silent block instead of a callback retry.

The realtime reference oscillator derives phase from each absolute note offset with short endpoint fades. It sums overlapping voices in the active sample interval and duplicates the result to chosen outputs. This makes seek and stop independent of prior note events. Play/Pause preserves position, Stop seeks to zero, and end-of-project pauses at clip extent. Plan replacement remaps the playhead using musical position at a block boundary. Display position comes from processed output frames and refreshes at 30 Hz; host/device latency is not yet subtracted and the display can lead the audible signal. There is no loop, recording, plugin processing or latency compensation in this slice. No file I/O, Session locks, allocations or resource destruction are intended inside the KJ callback. Allocation and deadline profiling are separate acceptance checks.

Audio opens on first Play or Audio Settings. JUCE owns selected Windows backend, output endpoint, channel grouping, rate and buffer. ASIO is disabled. Switching device stops playback; the device-rate lifecycle callback invalidates the usable sample rate and the control thread prepares the matching plan. A failed initialization reports a status and leaves project editing available. Core playback tests verify sample alignment and seek. The optional silent hardware smoke renders inside the actual callback, observes signal before clearing output, and checks seek/pause/stop and a tempo-plan replacement without audible playback.
