# Framework, dependency and license review

## Desktop and native audio

**Preferred candidate.** JUCE 8.0.13 is the inspected baseline. It offers application lifecycle, window/input/DPI handling, accessibility, device and MIDI enumeration, buffers, formats, DSP, plugin hosting and native plugin editor embedding. Keep JUCE in the platform, device, hosting and desktop edges. Build original timeline/editor components and measure cursor/drag throughput, scaling and accessibility. An alternative native UI plus audio/device stack would expand integration and test surface. The old raylib path lacks the required audio host and desktop integration boundaries.

JUCE 8.0.13 framework modules are dual-licensed under AGPLv3 or the JUCE commercial EULA. Version/module matters because older JUCE releases did not use identical terms. Bundled libraries also differ; audit the enabled subset, especially ASIO and optional plugin SDKs. [Pinned JUCE terms](https://github.com/juce-framework/JUCE/blob/8.0.13/LICENSE.md) · [JUCE EULA](https://juce.com/legal/juce-8-licence/)

## Tracktion Engine

**Evaluated from source.** Graph reuse still requires a runtime spike and an audit of the selected components. Reference commit [691df2a](https://github.com/Tracktion/tracktion_engine/tree/691df2a80294ac331a3e09c0a4b6db1d53ef8d72).

| Concern | Observed seam and implication |
| --- | --- |
| Canonical ownership | `Edit` holds JUCE `ValueTree` and an `UndoManager`. Adopting full Edit would make this tree a second owner unless KJ routes all mutations through it and binds its schema explicitly. |
| Identity and revision | Individual objects have `EditItemID` values. Preservation under snapshot rebuild, branching, import/remap and concurrent revision checks needs a fixture. Tree undo does not supply KJ base-revision or semantic merge contracts. |
| Scheduling and graph | The lock-free player accepts a node and custom thread-pool creator, exposes thread count and uses audio workgroup concepts. Determine whether full playback can accept the required KJ graph ownership without invasive forks. |
| Plugin parameters and state | `ExternalPlugin` wraps a JUCE processor, exposes latency and persists state as a blob in a tree. Map stable parameter IDs, automation and missing-plugin placeholders before depending on it. |
| Render and compensation | `Renderer` renders an Edit to a file; playback context exposes latency and the graph has delay utilities. Confirm impulse alignment across parallel branches, dynamic latency and offline/device parity. |
| Cost and maintenance | Full Edit would deliver substantial editing, render and plugin infrastructure at the cost of schema, transaction and lifecycle coupling. Graph-only reuse may reduce coupling but still requires adapter, licensing and update validation. An independent KJ graph offers control with a larger DSP and host implementation burden. |

Decision for this baseline is for KJ to own canonical state. Evaluate graph-only reuse and a one-way runtime projection from an immutable KJ snapshot. A spike must demonstrate stable ID mapping across edits, atomic abort, parameter introspection/restoration, a known impulse PDC fixture, interchangeable serial/parallel results and measured graph-swap costs. Do not retain both models as writable authorities.

## Distribution decision

The project owner approved relicensing KJ as [AGPL-3.0-only](../../LICENSE) on 2026-12-01. Use JUCE's AGPLv3 option for the planned open-source integration. The commercial JUCE EULA is a separate licensing option provided by JUCE. Before integrating or distributing a linked artifact, pin the actual JUCE version and review the enabled modules, bundled dependencies and redistribution notices. See [ADR-006](../decisions/0006-agpl-licensing.md).

Tracktion Engine at the inspected revision offers GPLv3-or-later or commercial terms. AGPLv3 section 13 permits combining AGPLv3 work with GPLv3 work, with each part retaining its applicable terms and the AGPLv3 network-interaction requirement applying to the combination. Review its bundled components and JUCE requirements alongside the integration spike. [GNU AGPLv3](https://www.gnu.org/licenses/agpl-3.0.html) · [Pinned Tracktion terms](https://github.com/Tracktion/tracktion_engine/blob/691df2a80294ac331a3e09c0a4b6db1d53ef8d72/LICENSE.md)

## Other dependencies

C++20 provides strong types, spans, ranges, variants and compiler portability for the baseline. C++23 `std::expected` is a possible typed-result option after compiler and library coverage is measured; mixed warning and dependency support does not justify raising the language baseline now. Catch2 is pinned and test-only. Lua 5.4/5.5 have permissive terms and allocator/hook seams; compare maintained versions before pinning. An official MCP SDK is preferred with process isolation. No scripting or MCP package is installed. See [Third-party notices](../../THIRD_PARTY_NOTICES.md) and [runtime requirements](../specifications/12-scripting-runtime.md).
