# Windows pattern composition verification

See the [pattern contract and owner walkthrough](../engineering/midi-patterns.md) and the [persistence gate](windows-project-recovery.md).

| Check | Status | Evidence |
| --- | --- | --- |
| Project model, history and occurrence work | PASS | Source and note validation, independent and linked ownership, removal with references, undo/redo and per-occurrence scheduling and work limits. |
| Desktop editor and repository fixture | PASS | Isolated JUCE component workflow creates, renames, edits and places an unplaced four-bar pattern, edits linked notes, chooses Make Unique, duplicates independently and saves/reopens. The bundled Harbor Signals fixture is an editable 16-bar arrangement. |
| Independent Windows IPC and MCP | PASS | Both external sessions produced the same format 2 bytes as the native component workflow. Verified source and placement pages, invalid operation atomicity, undo/redo, and equal candidate and committed excerpt waveforms and measurements. |
| Owner composition and recovery | NOT RUN | Owner playtest, audible musical acceptance, native multi-DPI transitions and recovery dialog acceptance remain separate. |

Use the isolated desktop Release and headless Debug CTest suites. The desktop workflow writes `pattern-gui.kj` and light/dark captures to its run directory. From `services/mcp`, set `PYTHONPATH` to that directory, then run `tests/pattern_workflow.py --desktop KJ.exe --gui pattern-gui.kj --reports REPORT_DIRECTORY` with the locked adapter Python environment.
