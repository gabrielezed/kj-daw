# Contributing to KJ

Follow [AGENTS.md](AGENTS.md) and choose checks for the domain in the [handbook](docs/agents/README.md). Identify the product requirement, the owning module, compatibility implications and the acceptance gate before changing behavior. Each proposed public operation must name its units, validation, permissions and history effect. Prepare richer project fixtures when a regression depends on timing, routing, history or format.

Run the appropriate [build and test presets](docs/agents/environment.md). Review staged and unstaged diffs, compare programmatic and GUI paths where available, and document evidence using the [status vocabulary](docs/agents/testing.md). Keep owner sessions and platform SDKs outside the tracked tree.

Use the [Git workflow](docs/agents/git-workflow.md) for branches, checkpoints, review and integration.
