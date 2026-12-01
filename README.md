# KJ

**KJ** (pronounced *Kay Jay*) is an open-source DAW in development for musicians who compose, record, and mix. Musicians can edit projects directly and optionally connect Codex to work on the same notes, clips, automation, and tracks.

The first planned demo starts with an existing beat. Codex reads the drum mapping, adjusts the hi-hat accents in a variant, and returns a short audio preview. The musician can keep the variant, edit it manually, or return to the original.

## Developer documentation

- [Product specification](SPEC.md) — full DAW requirements and shared contracts.
- [Technology stack and licensing](docs/stack.md) — recommendations, alternatives, and open decisions.
- [Implementation plan](docs/implementation-plan.md) — verifiable milestones starting with Codex integration.

## Run the desktop prototype on Windows

Install Git and the WinLibs POSIX UCRT toolchain (GCC, CMake, and Ninja). With the toolchain's mingw64/bin directory on PATH, run the following from the repository root. The first configure downloads the pinned raylib 5.5 sources.

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
.\build\kj.exe
```

KJ Studio opens with a four-bar drum arrangement. Press Space to play or stop. Select a bar in the arrangement and edit its sixteen steps below. Left-click toggles a hit and right-click cycles its velocity. Each instrument has a mute switch and a gain slider. The tempo controls span 40–240 BPM. Save and Open preserve the arrangement and mix in a .kj session. Export WAV writes the same mix as 48 kHz stereo PCM. The bright and dark themes use Windows Segoe UI. Press T or use the theme button to switch. Windows stores this preference in %LOCALAPPDATA%/KJ/theme.txt. Codex session integration is planned.

The repository includes the [GNU GPL version 2](LICENSE) license text.
