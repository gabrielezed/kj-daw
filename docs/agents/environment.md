# Development environment

The first verified environment is Windows 11 Pro build 26200, x86-64, GCC 16.2.0 WinLibs UCRT/POSIX threads, Ninja 1.13.2 and CMake 4.4.4. Build outputs live under `.local/build/<preset>`. No system-wide PATH edits are needed. For the existing WinGet layout:

```powershell
$kjWinLibs = (Get-Item "$env:LOCALAPPDATA/Microsoft/WinGet/Packages/Brecht*/mingw64/bin").FullName
$kjCMake = (Get-Item "$env:LOCALAPPDATA/Microsoft/WinGet/Packages/Kitware*/cmake-*/bin").FullName
$env:PATH = "$kjCMake;$kjWinLibs;$env:PATH"
cmake --preset debug -DCMAKE_CXX_COMPILER=c++
cmake --build --preset debug
ctest --preset debug
```

If multiple toolchain versions match, select one directory explicitly. For MSVC, enter a Visual Studio Developer Shell and select a fresh build directory or user preset. Linux requires a C++20 compiler, Ninja, CMake 3.24+ and git, which applies the Lua patches. The Linux sanitizer preset enables ASan and UBSan. `KJ_CLANG_TIDY=ON` is optional and requires clang-tidy. TSan and native device SDK setup remain platform-specific work.

For a debug session, launch the Debug CLI with the fixture arguments in the [README](../../README.md) and set breakpoints in `Session::prepare` or `read_project`. `RelWithDebInfo` is intended for profiling. Use a user preset to configure per-machine compiler and IDE paths. The current CLI uses the chosen toolchain's shared runtimes if linked dynamically. Packaging, dependency bundling and runtime smoke tests on a clean machine are pending.

## Windows desktop

JUCE 8.0.13 rejects MinGW. Use an x64 MSVC developer environment or configure the include, library and tool paths from a local MSVC toolchain and Windows SDK. The first local desktop verification used MSVC 19.44.35230 and SDK 10.0.26100.0 in `.local/sdk/desktop-toolchain`, downloaded from Microsoft manifests into the ignored workspace, with no machine PATH changes. The compiler and SDK are development dependencies. The release executable uses the normal Windows MSVC redistributable.

```powershell
cmake --preset desktop-release
cmake --build --preset desktop-release
ctest --preset desktop-release
& .local/build/desktop-msvc/kj-desktop_artefacts/Release/KJ.exe
```

Keep a separate build directory from WinLibs. Running `kj-headless` or configuring a headless preset never downloads JUCE. No project ships with the desktop: verification builds read `tests/fixtures` from the source tree.

## MCP worker

The [MCP worker](../engineering/mcp.md) needs the Go version in `services/mcp-worker/go.mod` to build and nothing to run. Its Windows workflows are a test harness on Python 3.13 x64. Install the hash-locked dependencies from `tests/mcp/requirements.lock` in a virtual environment and run `tools/test-mcp.ps1 -Server <kj-mcp.exe>`. CMake and the normal desktop and headless workflows need neither.
