# Why keep instrument identity out of the mixer?

- ID: providers
- Category: system
- Scope: Provider registration, DSP and dependency direction
- Reviewed: 66e72f275ca6f628cd2716549a686a475f75fb3f
- Implementation: implemented
- Evidence: [Provider checks](../verification/windows-device-providers.md) cover link isolation and extension.
- Sources: [Target graph](../../CMakeLists.txt), [ownership](../agents/architecture.md), [ADR-016](../decisions/0016-device-provider-boundaries.md)
- Related: [Playback](playback.md) · [Admission](instruments.md)
- Limits: New provider categories can require separate contract review.
- Open: Which graph port and tail descriptors are needed for inserts beyond the current instrument contracts?
- Currency: current

## Explanation

If a mixer switches on instrument names, adding an instrument changes playback, offline rendering and often discovery independently. A portable document could then depend on whatever code happens to be installed. Keep structural validity in Project. Resolve capabilities from a catalog at use time.

Trace [Reference Sine](../../providers/native/reference_sine/reference_sine.cpp), [Poly Synth](../../providers/native/poly_synth/poly_synth.cpp) and [Sampler](../../providers/native/sampler/sampler.cpp) back to registration. They own synthesis or sample behavior. A generic audio binding lets the sampler consume verified resources without teaching storage its controls. [Device contracts](../engineering/device-providers.md) let prepared notes and retained processors have different lifetimes behind shared discovery.

For another provider in an existing category expect a module, explicit composition and verification. Inspect the diff for new names in API, MCP, transport, generic editors and format code. Exercise discovery with and without registration and link the core without concrete providers. Frozen numeric mappings stay in compatibility. A genuinely new port or lifecycle requirement needs its own ADR.
