# Git workflow

The engineering increment owns the branch and pull request. Agent sessions resume that work. Keep `main` as the integrated baseline and ordinarily maintain one active unintegrated development branch. Use work-based names such as `codex/live-session-control`, `fix/project-recovery` and `spike/plugin-isolation`. Use a temporary branch or worktree only for an independent hotfix, experiment, parallel workstream or recovery. Record its reason, scope and exit condition. Reserve tags for releases, milestones and deliberate recovery references.

## Start or resume

Run `git status --short --branch`, `git branch -vv`, `git remote -v`, `git log -n 10 --oneline` and `git fetch --prune`. Inspect the open pull requests, [milestone](../roadmap/active-milestone.md) and [handoff](handoff.md). Identify HEAD, upstream, divergence, unpublished commits and ownership of local changes. Reuse an existing appropriate branch and PR. Prefer fast-forward updates when needed. Preserve owner changes and avoid automatic stash, reset, checkout, or merge-producing pulls.

## Commit and publish

Checkpoint coherent, reviewable changes with descriptive English subjects. Use task IDs when helpful. Inspect the diff and staged paths, run applicable checks and `git diff --check`, update affected records, and exclude credentials, private data, owner changes outside scope and generated artifacts. Stage explicit paths when ownership differs. Document incomplete work and checks in backlog and handoff.

Before pushing, verify the destination, divergence and exact commits to publish. Push meaningful checkpoints normally. Published history requires explicit authorization to rewrite. Reuse the PR for the increment, including follow-up fixes. Use the repository template. Keep the PR draft while required verification remains incomplete. On a branch carrying multiple checkpoints, distinguish their scope and gates in the PR.

## Integrate and retire

Review the diff, conflicts, tests, invariants, docs and acceptance before promotion. The project owner authorizes integration. Use PRs to integrate into `main`. Prefer a merge commit for a series of meaningful checkpoints so their SHAs remain traceable, and consider squash for a single logical change with incidental fixups. Keep settings changes subject to owner approval.

After an authorized merge, verify the PR and integrated content, including squash cases. Fast-forward the local baseline when safe. Delete retired branches only with authorization and after checking for unique work and retained recovery references. Record the branch, PR, integrated baseline and next task in the handoff.

At the next significant bootstrap, reconcile the handoff with the actual merged PRs and resolved `origin/main` before using its branch instructions. Record a completed integration in the next authorized documentation checkpoint. A stale draft reference does not authorize reopening or extending a merged PR.
