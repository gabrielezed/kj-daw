# Local workspace and data

Use `.local/reference` for read-only checkouts, `.local/sdk` for downloaded dependencies, `.local/build` for CMake outputs and `.local/reports` for compact evidence. Add plugin fixtures, runtime sandboxes, disposable test projects, screenshots, benchmark results and recovery directories as needed. Track only synthetic or redistributable fixtures. Existing `build` and `build-desktop` directories belong to the archived prototype.

A test runner may clean files it has created after closing child processes. Verify resolved paths, fixture ownership and reparse points before recursive removal. Keep personal sessions, credentials, commercial plugins and private assets outside owned fixture paths. Use a copy to test format migration. Preserve failures and approved acceptance evidence before pruning generated runs. Never clean a staging directory while a writer is active.
