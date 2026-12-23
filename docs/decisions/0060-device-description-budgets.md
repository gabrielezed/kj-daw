# ADR-060 | Separate budgets for loading plug-ins and describing them

Status: accepted for [#150](https://github.com/gabrielezed/kj-daw/issues/150), which the owner asked to fix on December 23, 2026.

**Context.** A complete device discovery reply had to fit in the 2 MiB live response, so the catalog gave all loaded devices together 1,536 KiB of descriptions. Two or three large VST3 plug-ins used it up, and the next one was refused. The loading order decided which plug-ins a musician could use, even with no agent connected.

**Decision.**

- Loading is bounded per plug-in (16 MiB of estimated descriptions) and per session (128 MiB). Every plug-in that the VST3 host can represent, with 2,048 parameters and 16 choices each, fits its own allowance. A refusal names the plug-in and gives the used and available amounts.
- A reply is bounded where it is built. `write_discovery` and `write_instrument_types` take a byte budget. The live gateway spends 1,536 KiB on device types in discovery and 1,024 KiB in track pages. The headless CLI has no such limit and always describes every device in full.
- Every device stays in the list. When the descriptions exceed the budget, the largest devices carry `parameterCount`, `operationCount` and `parametersOmitted: true` instead of `parameters` and `operations`. The choice depends on size, not on loading order.
- `devices.describe` (`kj_query` kind `device_type`) returns one loaded device with its operations and a page of its parameters, optionally those whose ID or label contains a text. One parameter, and the operations of one provider, are bounded at 256 KiB so that a page always fits.

**Alternatives.** Raising the shared limit would exceed the response size. Removing parameters from every list would break clients that read them with a few small devices loaded. Paging the discovery reply would spread one device over several replies.

**Consequences.** This replaces the aggregate metadata budget of [ADR-023](0023-vst3-instrument-admission.md). Clients must handle a listed device without `parameters`. The limits of 32 additional instruments and 64 additional effects per session remain.

**Reconsider** if loaded descriptions become a measurable share of memory, or if the live response limit changes.
