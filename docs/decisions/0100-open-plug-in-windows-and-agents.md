# ADR-100 | Open plug-in windows do not stop an agent's measurements

Status: proposed, implemented for #245. Extends [ADR-049](0049-vst3-process-isolation.md) and [ADR-051](0051-agent-save-and-export.md).

**Context.** The window of a VST3 plug-in can hold changes that are not in the project yet. KJ then refused every agent render, measurement and edit with a message that named no window. The musician did not know that an agent was waiting, and the agent did not know for what.

**Decision.**

- **Renders and measurements use the committed revision.** Render, analysis, track table, sample and fit analysis never needed the window: they read an immutable snapshot. Their reply lists the open windows in `pendingEditors` with channel, slot, position, device name and state, so the agent can say what it did not hear. The change stays in the window and can still be applied.
- **A window that does not answer never blocks them.** KJ does not wait for it, and lists it as `not responding`.
- **Export asks.** The confirmation names the windows and offers **Apply the changes, then export** or **Export without the changes**. With Allow All in This Session there is no question: KJ exports without them and the result lists them.
- **What would lose or mix up work is still refused:** save, undo and redo, history, Render to Audio, which writes into the project, and an edit of the same slot.
- **Every refusal names the window,** in the message and in `details.editors`: track, slot, position and plug-in.
- **The musician sees who waits.** After a refusal the footer says which client waits for which window, with **Apply** and **Close**. The notice goes away when the window is settled, the client disconnects or the approval time passes. Close keeps the usual question before anything is discarded.

**Alternatives.** Applying the changes automatically would commit a half-finished gesture and add undo steps that nobody asked for. Rendering with the pending state would measure something that no revision holds.

**Consequences.** A measurement can differ from what the musician hears while a window has changes. `pendingEditors` is how the agent knows.

**Evidence.** `tests/mcp/vst3_workflow.py` renders, edits and applies beside an open and a hung editor, `tests/mcp/files_workflow.py` exports with both answers, and the desktop workflow checks the notice.
