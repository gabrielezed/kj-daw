# ADR-027 | Reparent tracks as one edit

The owner needs to move existing tracks into nested folders. Recreating tracks would invalidate references, selection and device ownership. API 1 adds `tracks.set-parent track:trackId parent:trackId` to routing discovery. A zero parent places the track at the end of the root list. An existing parent receives the moved track as its first child, consistent with child creation. Specifying the current parent leaves order unchanged.

Move the contiguous subtree in preorder. Retain all descendant relationships, track identities, content, mix settings and explicit routes. Reject missing IDs, cycles and any result exceeding eight levels including roots. The session validates the complete candidate and applies the edit with revision checking and shared undo. Project format 9 already stores parent IDs and order. General sibling ordering and implicit bus routing remain separate decisions.
