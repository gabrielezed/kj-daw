# Windows project recovery verification

PERSIST-001 uses disposable copies of the original format 1 Evening Study golden fixture. The process harness compiles checkpoints into a separate test executable and uses a separate Windows process to terminate the paused child. The shipping headless and desktop targets contain no test checkpoint control interface.

| Check | Status | Evidence |
| --- | --- | --- |
| Published project and format 1 compatibility | PASS | Golden file, allocator and IDs, malformed record and unsupported-version rejection, round-trip saves, headless and desktop reopen. |
| Child interruption and retry | PASS | Before and during the payload, after write, validation and flush, before publication, immediately after the native move, after confirmation, and between removing intent and ready. Recovery interrupted twice before publication and during explicit discard. |
| Prior file and recovery choices | PASS | Prior file digest retained before publication, candidate promotion including first save, separate candidate copy, explicit discard, and repeat status checks. |
| Ownership, unsafe inputs and failures | PASS | Second process, Windows case alias, hard-link rejection for writes, lock release after termination, read-only file replacement failure, external edit, corrupt candidate and records, foreign metadata and unexpected file preservation. |
| Unsaved workspace | PASS | Fault harness tests the real workspace save state after an injected partial write, an external disk edit and an unconfirmed outcome after the native move. |
| Native recovery dialog across DPI, owner walkthrough | NOT RUN | Separate desktop acceptance. |
| OS crash, physical power loss and unusual filesystems | NOT RUN | Process termination does not exercise those scenarios. |

Commands from the repository root are `ctest --test-dir .local/build/pattern-debug --output-on-failure` (WinLibs GCC 16.2.0 Debug, 6/6) and `ctest --test-dir .local/build/desktop-pattern-composition --output-on-failure` (MSVC 19.44.35230 Release x64, Windows SDK 10.0.26100.0, JUCE 8.0.13, 8/8). The MSVC suite includes the isolated JUCE workspace and running desktop IPC regressions. Use `-R storage-process-recovery -V` for the process run folder and retained evidence.

The PERSIST-001 checkpoint is `da01d9fc894ae129016e6cd3838eb8d9896af58e`. The suite was rerun on the clean [format 2 candidate](windows-pattern-composition.md#candidate), which migrates the retained format 1 golden file to a disposable format 2 base before exercising faults. Both published versions and the unknown-version rejection remain covered.

The current process harness migrates the original golden file into a disposable format 3 base and interrupts publication of a candidate with tempo and meter changes. Promoted and copied recovery candidates verify both timing records. See the [TIME-001 run](windows-musical-timeline.md) for current artifact and suite evidence.
