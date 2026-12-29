# ADR-125 | A plug-in edit needs a cause

Status: proposed, implemented for #244. Refines the editor checkpoints of [ADR-023](0023-vst3-instrument-admission.md).

**Context.** The owner opened and closed the window of an equalizer without touching it, and KJ saved a new plug-in state with the same readable values. KJ compared bytes and took each difference for an edit. A false edit adds an undo step, marks the project as changed and lights the lamp of a label ([ADR-105](0105-device-labels.md)).

**How other hosts do it.**

- VST3 brackets a parameter edit with `beginEdit` and `endEdit`. [`setDirty`](https://steinbergmedia.github.io/vst3_doc/vstinterfaces/classSteinberg_1_1Vst_1_1IComponentHandler2.html) only says that something besides parameters changed since the last save. It does not say who changed it.
- Ardour and Tracktion Engine react to what the plug-in announces. Neither path compares state bytes, so a change without a notice is not an edit until the project is saved for another reason ([Ardour](https://github.com/Ardour/ardour/blob/master/libs/ardour/vst3_plugin.cc), [Tracktion](https://github.com/Tracktion/tracktion_engine/blob/develop/modules/tracktion_engine/plugins/external/tracktion_ExternalPlugin.cpp)).
- WaveLab compares states like KJ, and has the same false edits: "some plugin, unfortunately, change their internal state without a user change" ([Steinberg forum](https://forums.steinberg.net/t/montage-modification-detection-issue/157935)).

Notices alone are not enough for KJ. A plug-in can load a cabinet without telling the host, and the project must not lose it.

**Decision.** A new state is an edit only with a cause:

- a parameter gesture (`beginEdit`), or
- a click, wheel, key or drag inside the window, its menus or its dialogs, or
- **Apply to track**, which always saves what the window holds.

Until then a difference belongs to the plug-in. KJ remembers that state and compares later edits with it, so the first click does not bring it along. It reaches the project together with the next real edit. The title bar is no cause. Once there was a cause, every later difference counts until the window closes or loads another state, because a plug-in can finish loading a file long after the click.

If KJ cannot see the input, every difference counts, as before. This is so for views in another thread or process, such as web views.

**Consequences.** `setDirty` or an unbracketed `performEdit` without input is no edit. A plug-in that changes by itself after a click can still cause an extra step. Plug-ins that remember the size of their window count a resize with their own handle as an edit.

**Alternatives.** Ignoring silent changes would lose loaded files. Comparing only parameters would miss them too. Parsing vendor bytes is not possible in general.

**Reconsider** if a plug-in that draws in another process shows false edits.

**Evidence.** `tests/vst3/editor_protocol_tests.cpp` and `tests/vst3/editor_probe.cpp`. The cause in the owner's equalizer is inferred from the source, not reproduced with that plug-in.
