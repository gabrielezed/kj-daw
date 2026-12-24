# ADR-075 | Device values in the device's own words

Status: proposed, implemented for the first step of [#111](https://github.com/gabrielezed/kj-daw/issues/111).

**Context.** A hosted VST3 publishes each continuous parameter as a position from 0 to 1. Its saved state is opaque, and KJ's reads returned only the values that the project overrides. An agent could not know that a band sits at 2.4 kHz, or which position means 120 Hz, without the original editor.

**Decision.**

- **Two reads for every device.** `devices.values` returns a page of parameters with the current value, the text and unit the device shows, the text of its default, and a `source`: `explicit` in the project, `preset` inside the plug-in state, or `default`. `devices.value-for-text` turns a text into the value to write. Both are `kj_query` kinds and never change the project. Writing still uses `devices.set-parameter` and `inserts.set-parameter`, with preview and undo.
- **The plug-in answers in an isolated child.** A provider whose descriptors do not explain its values supplies `create_inspector`. For VST3 this is an offline child ([ADR-049](0049-vst3-process-isolation.md)) that restores the committed state, never plays and is never captured. Native devices answer from their descriptors, also in the headless CLI.
- **The desktop never waits.** One worker thread asks the child and remembers the answers for the last six device states. Until then the reply is `{"state":"pending"}`. The MCP worker asks again for up to 30 seconds, so an agent sees one answer. The child ends after 20 idle seconds.
- **A text counts only if the plug-in shows it.** Many plug-ins do not implement text input, and some hosts then read "120 Hz" as 120, the maximum. KJ searches the displayed texts itself and uses the plug-in's own reading only when the displayed text confirms it. Hz and kHz, and ms and s, convert. A number needs its unit when the plug-in shows one. The reply names the text really shown, because the nearest value can differ.

**Alternatives.** Publishing texts in discovery would call a plug-in thousands of times for values that change with other parameters. Accepting texts directly in a transaction would make a commit wait for a plug-in, and its result would depend on more than the project. Asking the processor that plays would add vendor calls to the process that must meet audio deadlines.

**Consequences.** Values come from the committed state: automation and changes still pending in an open editor are not included. Internal settings that a plug-in does not publish stay invisible. The first read of a state starts a process and restores the plug-in, so a large instrument can take seconds. A plug-in that shows a wrong text is reported as it is. The isolation protocol moves to version 4.

**Reconsider** the one-worker limit if agents often read several plug-ins at once.

**Evidence.** `tests/unit/device_values.cpp`, `tests/unit/device_reader.cpp`, the `vst3-effect-workflow` and `vst3-abi-workflow` tests, and `tests/mcp/vst3_workflow.py` with the KJ fixtures. Commercial plug-ins from two vendors remain an owner check.
