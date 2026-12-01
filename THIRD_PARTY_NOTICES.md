# Third-party notices and distribution status

The repository retains its existing GPL version 2 license file. See [license and framework evaluation](docs/engineering/frameworks.md) for scope and unresolved terms.

| Dependency | Pin, acquisition and configuration | Terms and distribution |
| --- | --- | --- |
| Catch2 | [v3.8.1 archive](https://github.com/catchorg/Catch2/tree/v3.8.1), fetched only with BUILD_TESTING and SHA-256 checked by CMake | [Boost Software License 1.0](https://github.com/catchorg/Catch2/blob/v3.8.1/LICENSE.txt). Test binaries only. Retain the upstream notice when redistributing sources subject to BSL. |
| C++ runtime and threading | Supplied by the selected compiler and platform; local build uses MinGW-w64/GCC, UCRT and POSIX thread support | Runtime redistribution must be reviewed against the concrete packaged libraries. No installer or runtime redistribution is published by this baseline. |
| Platform libraries | Windows SDK/Win32 file replacement on Windows; standard-library filesystem on other platforms | Build environment only for this candidate. |
| JUCE, Tracktion, Lua, MCP SDK, plugin SDKs | Candidates only, with no build-time acquisition | Individual terms and exact versions must be pinned before integration. |

For a Catch2 update, review the upstream release and license, update the version and archive digest together, and run standalone Debug and Release tests on Windows and Linux. A core build with `BUILD_TESTING=OFF` has no fetched libraries.
