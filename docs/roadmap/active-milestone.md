# RT-001 Retained instrument foundation

**PARTIAL.** [Draft PR #11](https://github.com/gabrielezed/kj-daw/pull/11) follows the owner-authorized [EXPORT-001 merge](https://github.com/gabrielezed/kj-daw/pull/10) at `6ec7e37f055602f7d40654243c98156260f6d6f2`. Project format 7 and API 1 remain unchanged.

[ADR-021](../decisions/0021-retained-processors.md) and [Windows verification](../verification/windows-retained-processors.md) cover the independent stateful provider. PLUGIN-001 is BLOCKED on thread-affine lifecycle and shutdown. Resolve this before integrating external instruments. [Backlog](backlog.md) · [Deferred owner review](../verification/owner-acceptance.md)
