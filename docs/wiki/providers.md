# Why keep instrument identity out of the mixer?

- ID: providers
- Category: system
- Scope: Provider registration, DSP and dependency direction
- Reviewed: e76c0cc38ed033eb5be71890da3372f1bc02939f
- Implementation: implemented
- Evidence: [Provider checks](../verification/windows-device-providers.md) cover link isolation and extension. [Routing checks](../verification/windows-routing.md) cover the serial subset.
- Sources: [Target graph](../../CMakeLists.txt), [ownership](../agents/architecture.md), [ADR-016](../decisions/0016-device-provider-boundaries.md)
- Related: [Playback](playback.md) · [Admission](instruments.md)
- Limits: New provider categories can require separate contract review.
- Open: How should a retained effect signal changed timing?
- Currency: current

## Explanation

If a mixer switches on instrument names, adding an instrument changes playback, offline rendering and often discovery independently. A portable document could then depend on whatever code happens to be installed. Keep structural validity in Project. Resolve capabilities from a catalog at use time.

Trace [Reference Sine](../../providers/native/reference_sine/reference_sine.cpp), [Poly Synth](../../providers/native/poly_synth/poly_synth.cpp) and [Sampler](../../providers/native/sampler/sampler.cpp) back to registration. They own synthesis or sample behavior. A generic audio binding lets the sampler consume verified resources without teaching storage its controls. A parameter may name that binding as a position hint, so the generic editor draws it as a waveform marker without knowing the provider ([ADR-035](../decisions/0035-sampler-editing.md)). [Device contracts](../engineering/device-providers.md) let prepared notes and retained processors have different lifetimes behind shared discovery.

For another provider in an existing category expect a module, explicit composition and verification. Inspect the diff for new names in API, MCP, transport, generic editors and format code. Exercise discovery with and without registration and link the core without concrete providers. Frozen numeric mappings stay in compatibility. A genuinely new port or lifecycle requirement needs its own ADR.

[Drive](../../providers/native/drive/drive.cpp) demonstrates the static stereo effect category. The [composition root](../../apps/composition/devices.cpp) registers one descriptor. The mixer receives prepared coefficients and a function pointer. [ADR-029](../decisions/0029-processor-effects.md) adds retained processor effects with independent state and lifecycle.

The [native mix processors](../../providers/native/mix/mix.cpp) use the retained lifecycle for dynamics, filters and time effects. The [Sampler](../engineering/native-sampler.md) keeps marker encoding private and publishes indexed reads and edits.
