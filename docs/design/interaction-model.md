# MIDI workspace interactions

KJ opens an empty project. Use **File → Open Evening Study** for a six-track editable copy. Save As creates your own project file. The arrangement uses project time and meter-aware bars. The piano roll uses source-relative time and a local 4/4 grid. Both use 960 ticks per quarter. The Snap menu offers binary and triplet subdivisions, bar snap and Off. The transport shows musical position, elapsed time, active BPM and signature. Double-click BPM to edit the tempo point active when editing begins. Enter confirms and Escape cancels.

The docked **Patterns** library is optional and usable from the keyboard. It shows each pattern's name, length and use count. The arrangement marks shared patterns and the piano roll names the source and displays the linked use count. **Make Unique** is available from the clip context and Edit menus. [Pattern workflow](../engineering/midi-patterns.md#desktop-walkthrough)

The floating **Channel Rack** (Ctrl+R, draggable and resizable within KJ, Escape to close) selects multi-instrument patterns and edits their canonical note sources. The **PATTERNS** arrangement lane places and moves whole patterns. Press Enter from a selected placement or double-click it to return to the rack. See the [Channel Rack walkthrough](../engineering/channel-rack.md#desktop-walkthrough).

| Surface | Interaction |
| --- | --- |
| Track header | Click selects the track. Double-click the track column, use + Track or press Ctrl+T to name a new track. Shift-double-click a header or use Ctrl+Shift+T on the selected parent for a subtrack. Enter confirms and Escape cancels. Nesting does not route audio. Right-click and choose Track Properties to edit its name, then press Enter. Compact, Standard and Tall change the track lane height. |
| Arrangement | Double-click a lane to create a one-bar clip, or select Draw and click. Double-click a clip to focus the piano roll. Click or Shift-click/Control-click to select clips. Drag horizontally or to another track. Drag the right edge of a single clip to resize it. Clip Properties edits name, start and length. Clip overlap is allowed. Resize preserves notes and cannot trim through a note. |
| Conductor | Toggle the Tempo and Meter lanes above tracks. Double-click to enter a point or edit its exact values. Right-click a marker to edit, move or remove it. Only the initial points' values can change. Edits share project Undo and Redo. |
| Track instrument | Select a track and use Track Instrument from the Track menu or its mixer strip. Select an instrument, shape the oscillator and envelope, and use Audition. The piano roll uses the placed track's instrument or Reference Sine in the pattern library. |
| Mixer | Choose Mixing or View → Mixer. Select a channel name or pinned bus to inspect its ordered slots. Choose a slot to edit, bypass, reorder or remove it. Scroll horizontally for more tracks. Edit gain or pan by slider or numeric field. Mute and Solo act on the routed signal. The master has its own gain, stereo meter and clipping indication. |
| WAV export | Choose File → Export Stereo WAV and confirm replacement if needed. The export row reports real frame progress for the admitted project snapshot. Cancel export stops the worker before publication and preserves the previous destination. Playback and editing remain available. [Local export](../engineering/production-export.md) |
| Piano roll | Click inside the clip to add a note. Drag while creating to set duration. Drag existing notes to move time and pitch, or drag their right edge to resize. Shift-click or Control-click toggles selection. Shift-drag over empty space makes a rectangle selection. Click the piano keys to audition a pitch without editing the project. Group moves preserve off-grid timing and change the full selection by the same snapped offset. Alt-click cycles overlapping notes, and very short notes retain a move area. |
| Velocity | Drag a handle vertically to adjust the note or the existing selection, preserving relative velocity up to MIDI limits. Nearby simultaneous notes have staggered handles. Select a note in the grid to target a handle when several values overlap, or enter its exact velocity in the inspector. |
| Navigation | Use each horizontal scrollbar or Shift+wheel. Wheel scrolls tracks or pitches. Control+wheel zooms about the pointer. Alt+wheel changes pitch height. Click either ruler to seek. |
| Layout | Open the Inspector through View, I or a Properties context item. Escape or an outside click dismisses it, and arrangement and piano roll retain the full width. Toggle Piano Roll in View or open a clip. Drag the divider to adjust editor height. Window bounds, theme and editor layout persist separately from the project. |
| Session on Windows | Enable Local Access opens the local endpoint. Review Connection Request shows the client's name and PID. Choose Read Only, Read and Edit or Deny. The menu shows authorized client scopes. Revoke All Access clears grants. Disable Local Access also closes the endpoint. |

| Shortcut | Action |
| --- | --- |
| Ctrl+N, Ctrl+O | New, Open |
| Ctrl+S, Ctrl+Shift+S | Save, Save As |
| Ctrl+B | Toggle Patterns |
| Ctrl+M | Toggle Mixer |
| Alt+T, Alt+M | Tempo or meter actions at the playhead |
| Alt+Left/Right | Seek to the previous or next bar with the conductor visible and arrangement focused |
| Ctrl+Shift+D | Duplicate selected placements linked |
| Ctrl+Z, Ctrl+Shift+Z or Ctrl+Y | Undo, Redo |
| Ctrl+A, Delete | Select all in active editor, delete. The note context menu also deletes the current selection. |
| Ctrl+C, Ctrl+V | In the piano roll, copy/paste notes in the internal musical clipboard. Paste starts at the snapped clip-relative transport position and rejects the whole batch when it will overflow the clip. In the arrangement, copy the selected clips and audio regions and paste them at the snapped playhead on the selected track, keeping their relative times and track distances. A pasted clip is an independent copy. Paste selects what it placed. |
| Ctrl+X | Cut the selected arrangement clips and audio regions. The next paste restores a cut clip with its own pattern data; later pastes copy it. |
| Region fades | Drag the small square at either end of an audio region's header to set its fade-in or fade-out (equal-power). Right-click a region for Crossfade with Overlapping Regions, which fades both sides of every overlap on the track, or Remove Fades. Trims and splits keep fades on their ends. |
| Normalize items | Normalize Items in the Edit menu, or Normalize Item in the region menu, sets each selected item's take gain so its own peak reaches 0 dBFS. The file is unchanged and the item gain stays free; Reset Take Gain clears it. The item header shows `[norm N dB]`. |
| Glue items | Alt+G or Glue Items in the Edit menu renders the selected audio items of each track into one new item and a new 32-bit float WAV asset, applying gain, mute, reverse and fades. The items must share one sample rate. One undo step restores the originals. |
| Item groups | Control+G groups the selected audio items and Control+Shift+G removes them from their groups, also from the Edit and region menus. Picking a grouped item selects the whole group, so moving, nudging, copying and deleting act on all of it. The item header shows the group number. |
| Time selection | Drag in the arrangement ruler to select a time range across all tracks; Shift+click extends it, Alt ignores snap, a plain click seeks and clears it, Escape clears it. Shift+S splits the selected (or all) audio items at both edges, Trim Items to Time Selection keeps only what lies inside, and Control+Delete deletes the contents of the range. Each is one undo step. With a time selection, Control+C and Control+X copy or cut the parts of audio items inside it (and MIDI clips wholly inside it); a paste keeps gain, mute, reverse, colour and fades. Left and Right arrows nudge selected audio items by the snap step. |
| Item properties | F2 or Item Properties in the region menu opens gain, mute, reverse, colour and fade lengths for one audio item. The region menu also toggles Mute Item and Reverse Item, sets Item Colour, and Heal Splits on Track rejoins contiguous pieces of one asset. Reversed items draw mirrored; muted items are dimmed. |
| A | Toggle automation mode (View > Automation). Each track row shows one envelope, Volume by default. Click adds a point and drags it (Alt ignores the grid), double-click removes one, right-click chooses Volume, Pan or a plug-in parameter and clears a lane. Dragging volume to the bottom edge writes silence. Lanes marked with `*` already hold points. |
| Track heights and folders | Drag the bottom edge of a track header to resize that track; double-click the edge to restore the default. Alt+Up and Alt+Down step the selected track's height. A track with subtracks shows a folder button that cycles open, compact (thin subtrack rows) and collapsed (hidden), as does Alt+C. Revealing a hidden track opens its folders. View > Reset Track Heights and Folders clears all overrides. Heights and folder states are workspace-local and are not saved in the project. |
| Versions | File > Versions (Ctrl+Alt+V) lists the checkpoints of the current variant, newest first. Ctrl+Alt+S or Save Checkpoint stores the current state. Open Version (or double-click) opens a checkpoint as unsaved changes, after keeping the current state as a checkpoint. New Variant keeps the current state as a new variant, starting from the open version. The variant menu switches variants; Rename and Remove act on the current one. A project must be saved once before it keeps versions. |
| Alt+S | Toggle snapping between Snap Off and the last resolution. Also Edit > Snap to Grid. The choice persists. Alt while dragging still ignores the grid. |
| Ctrl+D | Duplicate notes immediately after their selected time extent, or duplicate clips after their source placement. |
| Q | Quantize selected note starts to the current grid. Grid Off leaves the project unchanged. |
| Arrow keys | Move selected notes in time or pitch; Shift+Up/Down transposes an octave. Left/Right moves selected clips. |
| Space | Play/Pause. Stop returns to project start. |
| I | Open the Inspector for the current context. |
| Escape | Cancel a pending gesture, dismiss the Inspector and discard unsubmitted edits, or clear the current piano-roll selection. |
| +, - | Zoom the active editor. |

Right-click opens the editing context menu. Right-edge resize is supported; left-edge resize, drag erasing and gesture autoscroll are deferred. Focus in a text field gives keyboard input to that field. Typed inspector changes commit on Enter. Gestures have a transient preview and commit once against the original revision. The underlying project generation prevents applying a gesture to a newly opened project. Arrangement transactions report stale revisions; piano roll cancels a stale gesture. Control fields expose accessible names and tooltips/descriptions where implemented. A semantic accessibility tree for custom-painted notes/clips and full screen-reader verification remain open.

Production shows one browser at a time. Click the selected tab again to close it. Drag the divider to adjust width or double-click to reset. Instruments lists track assignments and opens the corresponding editor by click or Enter. Rack and Notes toggle contextual panes. Select a clip or lane to target the Piano Roll. Ctrl+M returns from Mixing.

## Whole audio files

Drop files over the arrangement to place them at the snapped horizontal position. Elsewhere use the playhead. File → Import Audio as Tracks uses the playhead too. Each file gets a new named track and one undo removes the batch. For a library asset choose Assets → New Track at Playhead. Right-click the header for Remove Audio from Track. Check [formats and memory limits](../engineering/audio-assets.md).
