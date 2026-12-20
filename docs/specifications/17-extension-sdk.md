# Extension SDK

**Proposed contract for REQ-10.** Begin with data-oriented operation schemas and versioned, isolated scripting packages. Manifest declares package ID, version, runtime range, host API range, entry points, reproducible dependency pins and requested capabilities. Resolve package graph and permissions before execution. Store package identity and materialized outputs in project metadata; report missing dependencies and preserve outputs on reopen.

Native ABI, distribution registry and custom real-time DSP extension boundaries require separate ADRs. If a native ABI is adopted, keep ownership and disposal explicit with size/version negotiation, opaque handles and no cross-ABI exceptions. Real-time extensions need verifiable resource budgets and an independent acceptance gate.

Test compatible/incompatible manifests, revoked capability, missing dependencies and project reopen with extension unavailable. Confirm uninstall leaves user-owned materialized content intact.

**Device extensions.** A device provider's public surface is its descriptor: parameters meeting the [programmability contract](../engineering/device-providers.md#programmability-contract) and, once accepted, provider-defined operations ([ADR-036](../decisions/0036-provider-semantic-operations.md)). Third-party extensions get the same depth of discovery and manipulation as native providers, never access to private functions, DSP internals or unrestricted code invocation. The developer SDK (SDK-001) generates its bindings from discovery so documentation and behavior cannot diverge.
