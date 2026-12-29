# ADR-037 | Scoped access to musical history

Status: implemented for API-008, pending integration review. [ADR-120](0120-song-switch-in-the-open-session.md) replaces the session boundary for desktop switches; live replacements keep it. Extends [ADR-032](0032-checkpoints-and-variants.md). [ADR-036](0036-provider-semantic-operations.md) remains proposed.

## Decision

Use the existing project writer and sibling object store. The [API registry](../../modules/api/include/kj/api.hpp) describes durable actions outside the musical command batch. The [gateway](../../modules/ui/core/LiveSession.cpp) checks the musician's exact grant, working revision and history token on the desktop control thread. The adapter discovers field types and forwards requests. A durable reference edit cannot be replayed as a musical undo step.

Keep three identities separate. A checkpoint hashes the immutable record including provenance and parents. Its snapshot hashes the serialized project. A variant uses its unique case-sensitive name as its reference key, independent of list order. Rename replaces the key. A session-scoped token binds the ordered checkpoint IDs, variant references and current variant to a workspace epoch. Successful live history changes, desktop history actions and writer changes invalidate old tokens, including rename cycles. The working revision still guards musical edits. The project format, history files and existing discovery profiles are unchanged.

Grant read, checkpoint, reference management and replacement separately. The desktop may protect work automatically. A live client must first checkpoint the exact state explicitly. This lets a musician authorize restoration without authorizing checkpoint publication. Recheck the protected object and media before leaving it. A selected target is resolved and prepared before publishing its reference. Ordinary checkpoint publication errors remove a newly created unreferenced record. If the atomic reference move succeeded before a flush error, reread the installed bytes to distinguish a visible publication from a failed move. Immutable media and snapshot objects can remain unreferenced. Removing a reference never collects objects.

A successful replacement reuses the desktop session boundary. It retains the writer and saved comparison, resets selection and transport, starts a new Session with fresh undo, and revokes old jobs and grants at generation synchronization. The live transition suppresses automatic plug-in loading. A historical read or isolated candidate leaves the current Session untouched. [Protocol and authority](../specifications/08-version-control.md) · [Windows evidence](../verification/windows-musical-history.md)

## Consequences

The alternatives of a second store, durable writes under project.write, or an automatic save on switch would split authority or overwrite the musician's file. Save and Save As stay local. The existing bounded store performs synchronous document and media verification on the control thread. Large projects can exceed the IPC wait budget. Inspect context after uncertain delivery and obtain new consent after replacement. This increment does not implement crash recovery for arbitrary interruptions of multi-file history publication, object collection, an operation log or HISTORY-002.
