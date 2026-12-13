# Current engineering handoff

Integrated main is `6ec7e37f055602f7d40654243c98156260f6d6f2`. The owner approved [EXPORT-001 PR #10](https://github.com/gabrielezed/kj-daw/pull/10) and removal of seven earlier integrated local and remote heads. Their commits remain reachable from main. Keep codex/long-form-export and the [verified binaries](../verification/windows-production-export.md), personal sessions and listening archives.

1. Resume codex/vst3-hosting in [draft PR #11](https://github.com/gabrielezed/kj-daw/pull/11). [Clean source and verification](../verification/windows-retained-processors.md) cover the generic test composition only.
2. Resolve [ADR-021 lifecycle risks](../decisions/0021-retained-processors.md). Verify cancellation and shutdown with a processor requiring message-thread services, slow retirement, dense replacement and pending play or loop requests. Keep external processing blocked until this passes.
3. Then address isolated discovery, trust, stable catalog lifetime, canonical editor checkpoints, missing-device recovery and independent MCP and production verification in PLUGIN-001. Reassess ROUTE-001 before effects. Keep [owner review](../verification/owner-acceptance.md) deferred and MUSIC-INTELLIGENCE independent.
