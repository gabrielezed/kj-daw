# What context follows a musician between panes?

- ID: workspace
- Category: system
- Scope: Desktop selection, local navigation and proposed layouts
- Reviewed: e76c0cc38ed033eb5be71890da3372f1bc02939f
- Implementation: partial
- Evidence: [MIDI exercises](../verification/windows-midi.md) and [offscreen audit](../archive/desktop-audit-2026-12-17.md) leave physical DPI open. [Routing checks](../verification/windows-routing.md) cover the serial subset.
- Sources: [Workspace state](../../modules/ui/core/WorkspaceState.hpp), [desktop contract](../specifications/15-user-interface.md), [interactions](../design/interaction-model.md)
- Related: [Model](model.md) · [Direction](direction.md)
- Limits: Production and Mixing are implemented. The full studies and owner approval remain open.
- Open: Can keyboard users recover the exact source, instance and focus after a remote deletion or dock collapse?
- Currency: current

## Explanation

At 9f70051 [New, Open and Close](../../modules/ui/workspace/Workspace.cpp) checkpoint the editor before checking saved content. The [comparison](../../modules/ui/core/WorkspaceState.hpp) includes master inserts and excludes allocator watermarks. See [Windows checks](../verification/windows-mix-foundation.md).

Resolve typed selection against each published snapshot. Track destination, selected placement and editable source answer different questions. Entering a pattern can expose many lanes. Choosing one lane targets its source and instrument. The [rack](../../modules/ui/patterns/ChannelRack.cpp) checks revision and project generation on delayed text edits. Apply the same discipline to a future destination picker.

Scroll, focus and split sizes belong to the workspace. A drag can preview locally, cancel on Escape or submit one transaction. Switching layout must never create a second undo stack. The [proposal](../design/layouts.md) keeps the playhead visible and separates the global ruler from local notes. A detached native editor must retain its owner relationship even when its strip scrolls out of view.

Ctrl+M docks the mixer under the arrangement, and its [signal path](../../modules/ui/workspace/SignalPath.hpp). The group selector pins one bus beside Master. Changing track selection returns the inspector to the arrangement track. The ordered chain follows the selected channel. [Matched views](../verification/windows-workspace.md) show the shared transport and contextual lower pane. Closing a browser retains musical selection. Producer and Sound Engineer presets rearrange panels without project changes, and FX buttons open the [FX chain](../../modules/ui/workspace/FxChain.hpp) ([UI contract](../specifications/15-user-interface.md#ux-002-editing-effects-and-layouts)).

A pinned bus is local context. Its gain and insert chain belong to the saved project. The [close guard](../verification/windows-routing.md#group-only-close-regression) compares group content even when tracks are unchanged.

Double-click the track column to name a track. Shift-double-click a parent for a child. Ctrl+R opens the floating rack. Transport sits below the workspace. See [track lanes](../decisions/0025-track-lanes.md) and [Windows checks](../verification/windows-workspace.md).

Double-click the displayed BPM to edit the active tempo point. Drop supported audio files as one batch. See [Windows checks](../verification/windows-workspace.md#inline-bpm-and-full-song-import).

[UX-002](../specifications/15-user-interface.md) adds Producer and Sound Engineer presets, Ctrl+M docking, cursor zoom and owned FX windows. Presets affect workspace preferences. Insert edits affect project history.
