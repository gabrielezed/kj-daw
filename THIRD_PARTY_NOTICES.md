# Third-party notices and distribution status

KJ is licensed under the [GNU Affero General Public License, version 3 only](LICENSE). Third-party dependencies retain their own licenses. See the [framework evaluation](docs/engineering/frameworks.md) for JUCE and its bundled components.

| Dependency | Pin, acquisition and configuration | Terms and distribution |
| --- | --- | --- |
| Catch2 | [v3.8.1 archive](https://github.com/catchorg/Catch2/tree/v3.8.1), fetched only with BUILD_TESTING and SHA-256 checked by CMake | [Boost Software License 1.0](https://github.com/catchorg/Catch2/blob/v3.8.1/LICENSE.txt). Test binaries only. Retain the upstream notice when redistributing sources subject to BSL. |
| C++ runtime and threading | Supplied by the selected compiler and platform; local build uses MinGW-w64/GCC, UCRT and POSIX thread support | Runtime redistribution must be reviewed against the concrete packaged libraries. No installer or runtime redistribution is published by this baseline. |
| Platform libraries | Windows SDK/Win32 file replacement on Windows; standard-library filesystem on other platforms | Build environment only for this candidate. |
| JUCE | [8.0.13](https://github.com/juce-framework/JUCE/tree/8.0.13), archive SHA-256 verified by [CMake](cmake/KJDesktop.cmake), enabled with `KJ_BUILD_DESKTOP` | [AGPLv3 option](https://github.com/juce-framework/JUCE/blob/8.0.13/LICENSE.md). Direct modules are GUI basics and audio devices. Transitive modules are graphics, events, data structures, core and audio basics. No plugin modules, web browser or ASIO are enabled. Preserve upstream and applicable bundled third-party notices when distributing. |
| MCP Python SDK and pywin32 | [mcp 2.3.0](https://pypi.org/project/mcp/2.3.0/), [pywin32 311](https://pypi.org/project/pywin32/311/), hash-pinned with transitives in [requirements.lock](services/mcp/requirements.lock) | MCP SDK MIT. pywin32 Python Software Foundation license. Separate optional service, with upstream license files retained if redistributed. The Windows dependency lock pins the concrete transitive set. |
| Tracktion, Lua, plugin SDKs | Candidates only, with no build-time acquisition | Individual terms and exact versions must be pinned before integration. |

For a Catch2 update, review the upstream release and license, update the version and archive digest together, and run standalone Debug and Release tests on Windows and Linux. A core build with `BUILD_TESTING=OFF` has no fetched libraries.
