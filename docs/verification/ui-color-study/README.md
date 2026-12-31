# UI color study for #321 — evidence only

This branch is not for merge. Product branch: `chatgpt/ui-colors`, source `59d3fefa181a06923810a84b4d2aa0d256e77ba2`, main baseline `b08ffad9`. The five-value palette candidate is a proposal, not part of the product PR. No image was recolored, cropped or synthesized.

Windows study source: `01f19edd5622739ad0e243205dccd5d7d26f14a8`. [Run 52954392717](https://github.com/gabrielezed/kj-daw/actions/runs/52954392717), [artifact 18326902718](https://github.com/gabrielezed/kj-daw/actions/runs/52954392717/artifacts/18326902718).

**PASS**: Windows MSVC build and capture step: KJ.exe `--capture`, `--verify-ui`, `--verify-effect-ui`, `--verify-instrument-ui`, each with a new empty folder for before and after. The temporary palette patch was restored and KJ rebuilt before normal tests. `proposal.patch` records the exact five substitutions. **FAIL**: the subsequent ordinary `desktop-workflow` test timed out at 45.02 seconds; 16 other desktop tests passed. Cause not established; no test or timeout was changed. That experiment is not the product acceptance run. **PASS**: [product CI 52954390309](https://github.com/gabrielezed/kj-daw/actions/runs/52954390309), all eight execution jobs, including the same desktop test and real-desktop MCP. **NOT RUN**: manual musician workflow and physical DPI changes.

Workspace images are unmodified KJ captures of the disposable Evening Study fixture: light 1280 × 800 and dark 1920 × 1080. Within each theme, before and after use the same scene and size. The stronger edges and darker light-theme accent/Play icon were inspected. `pixel-check.json` records original file hashes, dimensions and the presence of exact expected palette RGB pixels, independently of glyph antialiasing. It does not certify every composited state in the source table.

| Theme | Current palette | Candidate palette |
| --- | --- | --- |
| Light | ![Light before](light-before.png) | ![Light after](light-after.png) |
| Dark | ![Dark before](dark-before.png) | ![Dark after](dark-after.png) |

Additional observed images: [white EQ band numbers](eq-light-source-finding.png), whose contrast remains a deferred local policy issue; [dark Editor open switch](editor-open-dark.png), from the product run's MCP artifact 18325333469. Piano Roll note-name contrast remains source-derived: these workspace fixtures do not display the small note-name labels at this zoom.

`pairs.md` summarizes actual paint paths in both themes. `pairs.csv` enumerates the note-velocity/pitch-background states as well. To reproduce from this repository root: `mkdir -p .local/reports/colors`, then `python docs/verification/ui-color-study/contrast.py`. The script reads the unchanged product palette from modules/ui/theme/Theme.hpp and writes CSV/Markdown/JSON under .local/reports/colors. It uses the WCAG sRGB luminance formula after 8-bit alpha compositing. Tiny renderer quantization differences are disclosed in the PR; source calculations are distinct from screenshot inspection. See #321 for the complete findings, recommendations, limitations and contrast FAILs.

Scope and exit condition: independent Windows rendering experiment, completed when original captures and their calculation/source evidence are retained and linked in #321. This folder contains selected requested evidence only; owner songs, audio assets, build binaries and runtime projects are excluded. The branch and worktree are retained for review; no merge or deletion was performed.
