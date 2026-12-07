# ADR-018 Declared device audio resources

Status: implemented as a generic resource binding contract.

Providers may declare up to eight named audio bindings, each with a single optional project audio asset ID, declared requiredness and a channel limit. Format 6 stores sorted `audio-binding NAME ASSET_ID` records in the owning track. The project validates the reference graph without loading provider code. Reassigning an instrument replaces its binding state, while resetting parameters preserves it. A transaction can unbind and remove an asset in one step. A missing provider preserves the typed binding records.

The host resolves only declared bindings from the pinned project before calling a resource-aware preparation callback. Each resolved resource contains interleaved original-rate samples and a shared lifetime handle. Providers retain the handle for any borrowed memory. The callback receives prepared note state and never looks up an asset. Missing or incompatible required content makes the track unavailable. The production renderer reports missing dependencies. A device with no resources continues to use its original preparation callback.

Providers declare a bounded maximum post-note tail. The default stays at two seconds and the host cap is 120 seconds. Voice and overlap bounds still apply, and production render keeps its duration and intersecting note-frame limits. This permits finite long one-shots without silently truncating them. The current prepared output remains mono to preserve the established mixer and device compatibility contracts.

The full registry adds `devices.bind-audio`, `assets.rename` and `assets.remove`. The current live profile is `api.discover-assets`; revision-bound reads use `assets.list` and `resources.tracks`. Older discovery profiles preserve their prior operation and provider descriptor sets. The resource-aware profile includes all registered providers and their binding declarations.
