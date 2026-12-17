# What context follows a musician between panes?

- ID: workspace
- Category: system
- Scope: Desktop selection, local navigation and proposed layouts
- Reviewed: 66e72f275ca6f628cd2716549a686a475f75fb3f
- Implementation: partial
- Evidence: [MIDI exercises](../verification/windows-midi.md) and [offscreen audit](../design/audit.md) leave physical DPI open.
- Sources: [Workspace state](../../modules/ui/core/WorkspaceState.hpp), [desktop contract](../specifications/15-user-interface.md), [interactions](../design/interaction-model.md)
- Related: [Model](model.md) · [Direction](direction.md)
- Limits: Preset studies have no implementation or owner verdict.
- Open: Can keyboard users recover the exact source, instance and focus after a remote deletion or dock collapse?
- Currency: current

## Explanation

Resolve typed selection against each published snapshot. Track destination, selected placement and editable source answer different questions. Entering a pattern can expose many lanes. Choosing one lane targets its source and instrument. The [rack](../../modules/ui/patterns/ChannelRack.cpp) checks revision and project generation on delayed text edits. Apply the same discipline to a future destination picker.

Scroll, focus and split sizes belong to the workspace. A drag can preview locally, cancel on Escape or submit one transaction. Switching layout must never create a second undo stack. The [proposal](../design/layouts.md) keeps the playhead visible and separates the global ruler from local notes. A detached native editor must retain its owner relationship even when its strip scrolls out of view.
