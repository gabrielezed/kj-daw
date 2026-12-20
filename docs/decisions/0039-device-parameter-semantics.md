# ADR-039 | Device parameter semantics, rules and automation capability

Status: accepted by the owner on 20 December 2026; implemented for DEVICE-001 and extended for DEVICE-002. Extends the [programmability contract](../engineering/device-providers.md#programmability-contract) and [ADR-029](0029-processor-effects.md).

## Context

The owner direction of [20 December 2026](../reference/owner-direction-2026-12-20.md) requires every exposed device parameter to publish its semantics, validation constraints, dependencies and automation support. `ParameterDescriptor` published identity, type, range, unit, default, choices and two presentation hints. Cross-field rules lived only in each provider's `validate`, dependencies were undocumented, and nothing said whether a parameter could be automated. An agent configuring the Sampler had to guess that loop bounds act only in Sustain loop, or learn the start-before-end rule from rejected batches.

## Decision

Add four optional, trailing fields to `ParameterDescriptor`, so existing providers compile unchanged and no core module names a provider:

- `description`: one musical sentence, validated like a name.
- `active_when`: conditions that must all hold for the parameter to affect the sound. Each names another boolean, integer or choice parameter of the same provider and the values it must hold; booleans compare as 0 and 1.
- `constraints`: relations (`less`, `lessOrEqual`, `greater`, `greaterOrEqual`) to another numeric parameter of the same provider. They publish what the provider's `validate` already enforces; they do not replace it.
- `automatable`: the provider's opt-out for a parameter it cannot follow while running.

Catalog registration rejects rules that name unknown or same parameters, conditions on continuous parameters or with invalid values, and constraints on non-numeric parameters, and charges the extra text to the discovery budget. Discovery publishes `description`, `activeWhen` and `constraints` when present and `automatable` on every parameter. The host decides automation capability by role: instrument parameters are not automatable (AUTO-001), and a processor effect's continuous parameters are automatable unless the provider opts out. Each device type carries one `automation` entry with the encoding and limits. `automation.set` now rejects a lane for a registered effect's parameter that discovery marks not automatable, so the published flag and the command agree. Lanes on effects whose provider is not loaded are still accepted, as before, so saved projects keep their lanes.

The Sampler, Poly Synth and the test pulse provider publish descriptions; the Sampler publishes its loop, release, fade-out and key-tracking conditions and its two ordering constraints. A `[coverage]` test requires a description on every registered parameter and checks that each published strict constraint is exactly a rule the provider's `validate` enforces.

## Consequences

Agents can read what a parameter does, when it matters, which edits must be ordered and what can be automated, from discovery alone. Clients can predict a rejection before sending a batch. Descriptions are English text, not localized. Hosted VST3 parameters publish no description yet: the plug-in format offers a title and unit but no descriptive text. Constraints between more than two parameters and value-dependent ranges are not expressible and stay in `validate`.

## DEVICE-002 amendment

Within one batch, `devices.set-parameter`, `devices.reset-parameters`, `devices.bind-audio` and `inserts.set-parameter` range-check each value as it applies but defer the provider's `validate` (`DeviceCatalog::Check::deferred`). At the end of the batch the session applies the complete check once to the final state of every instrument and insert it touched that still exists. The whole batch fails atomically if any of them breaks a rule. Interdependent edits, such as moving a loop to a disjoint window, therefore need no order. Snapshot restoration (`CheckpointDeviceState`, `CheckpointInsertState`), assignment and insert creation still validate immediately.
