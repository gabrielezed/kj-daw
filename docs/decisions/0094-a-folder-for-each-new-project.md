# ADR-094 | A folder for each project that an agent saves first

Status: proposed, implemented for [#219](https://github.com/gabrielezed/kj-daw/issues/219), API-004-EXPORT. Narrows [ADR-069](0069-allow-all-in-this-session.md). The owner agreed to the question that remains with Allow All on December 25, 2026.

**Context.** A project that was never saved has no folder. Save As and exports of an agent then used the folder of the last project opened, so a new song landed inside another one. With Allow All in This Session nobody saw the destination first.

**Decision.**

- **A new folder.** The first file of such a project goes into a new folder inside the projects folder, by default `KJ Projects` in the user's documents, chosen in Settings > Projects. A Save As names the folder after the file, an export after the project. A name that exists becomes `Name 2`, so the folder is never shared.
- **One question.** KJ asks about that first file even with Allow All. The musician can choose another place. Later requests follow the client's usual rule.
- **It stays the project's folder.** Until the project is saved, KJ remembers the folder and puts its next files there. A place chosen for an export counts too, unless a KJ project already lies in it. The memory ends when the project is replaced or closed.
- **Nothing before the answer.** The folder is created when the musician agrees, and removed if the save or export could not start.
- **The destination is readable.** `session.describe` reports `destination` with `folder`, `belongsToProject` and `confirmationRequired`, only to a client that may save, export or manage presets.

A project with a file of its own behaves as before, and clients still propose a name and never a path.

**Alternatives.** Only asking would still propose a wrong folder. Only creating a folder would write unseen with Allow All. Refusing exports before the first save would block a quick bounce.

**Consequences.** A cancelled first export can leave an empty folder. Save As in the desktop still starts where its dialog was last used.

**Evidence.** `tests/unit/output_name.cpp`, and the Windows workflow `tests/mcp/files_workflow.py`.
