# Build identity and compatibility

Use the [Git workflow](git-workflow.md) for release, milestone and recovery tags.

Product version uses SemVer with pre-release labels and is emitted by `kj-headless --version`. Project format and operation API each have independent integer versions. Add capability descriptors compatibly where existing encodings are preserved. Incompatible project changes require a format bump, a migration with preserved originals, and reopen tests. Incompatible public operation changes require a version gate and change record. Working revision counters are scoped to a session.

Evidence records identify Git commit, worktree state, runner/toolchain, configuration and artifact hashes. Generate them alongside the artifact and retain the tested binary and test output together. Record packaging and runtime evidence separately from source validation. Before release, freeze version, build from a clean candidate, run required checks, record hashes and review license notices, changelog and owner acceptance.
