# ADR-103 | CPU load of each device, and renders refused before a plug-in starts

Status: proposed, implemented for #156. Extends [ADR-047](0047-windowed-render-budgets.md) and [ADR-049](0049-vst3-process-isolation.md).

**Context.** KJ counted faults and underruns for each plug-in and said nothing about time, so nobody could see which device made a project heavy. `kj-headless bench` measures cost per node, but not in the desktop and not for VST3. A render over the work limit was refused only after every plug-in had been loaded, which can take seconds.

**Decision.**

- **What is measured.** In live playback, the time around each instrument and each insert, native or VST3, with prepared notes or as a running processor. For a plug-in in its own process that is the time the callback waits for it, because that is what playback loses.
- **The number.** A share of the time that the audio of the callback lasts. 100% is the whole buffer, before the safety margin that isolated plug-ins must keep. `average` covers the last second of playback, `worst` is the heaviest callback of the last ten. Both stay as they were while nothing plays. A device that has nothing to do in a callback counts as zero.
- **How.** One `LoadMeter` per device, preallocated on the message thread. The audio thread reads the steady clock twice per device and block and publishes both numbers in one atomic word every tenth of a second. It never allocates, locks or logs. Meters belong to the slot, so an edit during playback keeps the reading. Auditions, offline renders and the separate mix for monitoring inputs ([ADR-101](0101-recording-with-low-latency.md)) are not measured.
- **Where it shows.** The FX chain has an LED readout on each row, and a mixer strip a line on its instrument and FX buttons, with figures in the tooltips. Clients read `loads` in `transport.meters`, one row per device of the tracks on the page, and `loadPercent` and `worstLoadPercent` in `hosting`.
- **Early refusal.** A project with isolated devices is first counted with silent stand-ins that report no delay and no tail. That is the least work the render can need, so a refusal there is certain and no plug-in process has started. The exact check still follows with the real devices.
- **The range offered then** leaves room for the longest pre-roll and the largest plug-in delay that KJ accepts, so it is admitted whatever the plug-ins report. It can be a few seconds shorter than the longest possible one. Projects with native devices only still get the exact longest range.

**Alternatives.** The CPU time of the plug-in process would leave out the waiting and the scheduling that make a buffer late. Measuring on every run, also offline, adds clock reads where `bench` already answers. Loading the plug-ins once and keeping their reported delay would make the offered range exact, but needs a cache that a new version of the plug-in can make wrong.

**Consequences.** The sum of the loads is a little below the load of the callback, which also mixes. Loads depend on the computer and the buffer size, so they are never saved in the project.

**Evidence.** `tests/unit/device_load.cpp` checks the windows, a slow device beside quick ones, no allocation in the mix, and an oversized render that starts no isolated device and whose offered range is admitted. `tests/desktop/EffectVerification.cpp` checks the FX chain and the mixer, and `tests/mcp/vst3_workflow.py` a slow VST3 effect through MCP.
