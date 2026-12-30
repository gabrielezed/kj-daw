# ADR-068 | Dedicated device panels

Status: proposed, implemented for Wave Synth (INST-003, G6). The owner accepted the panel on December 30, 2026.

**Context.** The generic editor lays out each parameter group as a panel of knobs. With 111 parameters, a drawable waveform and a modulation matrix, that is a long list without the relations between the controls. Generic code may not name a device, so the editor cannot special-case one.

**Decision.**

- **A registry at the composition root.** `ui::DevicePanels` maps a device type to a factory. `apps/desktop/panels.cpp` fills it and hands it to the workspace. A type without an entry keeps the generic editor. The panel's source lives with its provider and is compiled only into the desktop.
- **The host keeps the controls.** A panel asks `DevicePanelHost::control` for the control of a parameter and only places it. The generic editor still binds it, previews it while it moves, commits it on release and gives it its accessible name. A panel cannot write a parameter in another way.
- **Operations in one step.** `DevicePanelHost::invoke` runs provider operations in one commit. A stroke in the wave drawing area is one undo step, whatever its length.
- **State goes one way.** The panel receives committed state through `show` and unsaved values of a moving control through `hear`.
- **An extensible host.** `DevicePanelHost` is a struct of functions, so effect panels can add what they need without changing existing panels.

**Alternatives.** Layout hints in the parameter descriptors would put pixels in a public contract and still not draw a filter curve. Web views would need a second control style and their own accessibility work. A panel that owns its widgets would repeat the preview, undo and keyboard rules.

**Consequences.** A panel can do nothing that the public API cannot. Its author maintains its layout when parameters are added; the desktop test fails if a parameter has no control.

**Reconsider** when hosted plug-ins or third parties need to ship panels without being compiled into the application.
