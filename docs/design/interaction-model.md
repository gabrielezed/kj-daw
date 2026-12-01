# MIDI workspace interactions

KJ opens an empty project. Use **File → Open Evening Study** for a six-track editable project. The arrangement uses project time and the piano roll uses clip-relative time. Both use a shared tick/pixel transform at 960 ticks per quarter. Bar labels assume four quarter notes. The transport shows song position, elapsed time and global tempo.

| Surface | Interaction |
| --- | --- |
| Track header | Click selects the track. Edit its name in the inspector and press Enter. Right-click opens the track context menu. Compact, Standard and Tall change the track lane height. |
| Arrangement | Double-click a lane to create a one-bar clip, or select Draw and click. Double-click a clip to focus the piano roll. Click or Shift-click/Control-click to select clips. Drag horizontally or to another track. Drag the right edge of a single clip to resize it. The inspector edits name, start and length. Clip overlap is allowed. Resize preserves notes and cannot trim through a note. |
| Piano roll | Double-click empty space or use Draw; drag while drawing to set duration. Drag selected notes to move time and pitch, or drag their right edges to change duration. Shift-click/Control-click toggles selection. Drag empty space with Select for rectangle selection, and hold Shift to add from Draw. Group moves snap against the anchor while preserving relative offsets. |
| Velocity | Drag a handle vertically to adjust the note or the existing selection, preserving relative velocity up to MIDI limits. Nearby simultaneous notes have staggered handles. Select a note in the grid to target a handle when several values overlap, or enter its exact velocity in the inspector. |
| Navigation | Use each horizontal scrollbar or Shift+wheel. Wheel scrolls tracks or pitches. Control+wheel zooms about the pointer. Alt+wheel changes pitch height. Click either ruler to seek. |
| Layout | Toggle Inspector in View or on the toolbar. Toggle Piano Roll in View or open a clip. Drag the divider to adjust editor height. Window bounds, theme, editor height and panel visibility persist separately from the project. |

| Shortcut | Action |
| --- | --- |
| Ctrl+N, Ctrl+O | New, Open |
| Ctrl+S, Ctrl+Shift+S | Save, Save As |
| Ctrl+Z, Ctrl+Shift+Z or Ctrl+Y | Undo, Redo |
| Ctrl+A, Delete | Select all in active editor, delete |
| Ctrl+C, Ctrl+V | Copy/paste notes in the internal musical clipboard. Paste starts at the snapped clip-relative transport position. |
| Ctrl+D | Duplicate notes immediately after their selected time extent, or duplicate clips after their source placement. |
| Arrow keys | Move selected notes in time or pitch; Shift+Up/Down transposes an octave. Left/Right moves selected clips. |
| Space | Play/Pause. Stop returns to project start. |
| Escape | Cancel a pending gesture or revert an unsubmitted inspector edit. |
| +, - | Zoom the active editor. |

Focus in a text field gives keyboard input to that field. Typed inspector changes commit on Enter. Gestures have a transient preview and commit once against the original revision. The underlying project generation prevents applying a gesture to a newly opened project. Arrangement transactions report stale revisions; piano roll cancels a stale gesture. Control fields expose accessible names and tooltips/descriptions where implemented. A semantic accessibility tree for custom-painted notes/clips and full screen-reader verification remain open.
