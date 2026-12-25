# kj-script: Lua, the frame codec and nothing else. No kj library is linked: kj/value.hpp is only a header. The C++ runtime is static, so the
# program runs from any folder with an empty environment.
include(FetchContent)
find_package(Git REQUIRED)
FetchContent_Declare(Lua
    URL https://codeload.github.com/lua/lua/tar.gz/refs/tags/v5.5.1
    URL_HASH SHA256=ffed0b0e2987e66b0142491b26c63170ffd2d86e425ff3703799f4933fd91810
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    PATCH_COMMAND "${CMAKE_COMMAND}" "-DGIT=${GIT_EXECUTABLE}" "-DSOURCE=<SOURCE_DIR>"
        "-DPATCHES=${PROJECT_SOURCE_DIR}/third_party/lua/patches" -P "${PROJECT_SOURCE_DIR}/cmake/ApplyPatches.cmake"
)
FetchContent_MakeAvailable(Lua)
FetchContent_GetProperties(Lua SOURCE_DIR KJ_LUA_SOURCE)

# The io, os, package and debug libraries are not even compiled. As C++, Lua raises errors with exceptions, so the
# bindings can hold C++ objects safely.
set(KJ_LUA_FILES)
foreach(file lapi lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject lopcodes lparser lstate lstring ltable ltm
        lundump lvm lzio lauxlib lbaselib lcorolib lmathlib lstrlib ltablib lutf8lib)
    list(APPEND KJ_LUA_FILES "${KJ_LUA_SOURCE}/${file}.c")
endforeach()
set_source_files_properties(${KJ_LUA_FILES} PROPERTIES LANGUAGE CXX)
add_library(kj_lua STATIC ${KJ_LUA_FILES})
target_include_directories(kj_lua SYSTEM PUBLIC "${KJ_LUA_SOURCE}")
target_compile_features(kj_lua PUBLIC cxx_std_20)

add_executable(kj-script apps/script-host/main.cpp apps/script-host/runtime.cpp apps/script-host/sandbox.cpp modules/script_protocol/script_frames.cpp)
target_include_directories(kj-script PRIVATE modules/script_protocol/include modules/foundation/include)
target_link_libraries(kj-script PRIVATE kj_lua)
kj_configure(kj-script)

set_target_properties(kj_lua kj-script PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(MSVC)
    target_compile_options(kj_lua PRIVATE /W0 /utf-8 /EHsc /guard:cf)
    target_compile_options(kj-script PRIVATE /guard:cf)
    target_link_options(kj-script PRIVATE /GUARD:CF)
elseif(MINGW)
    target_link_options(kj-script PRIVATE -static)
endif()
if(KJ_SANITIZERS)
    # The parent discards the error stream of the child, so a finding must end the process to be noticed.
    target_compile_options(kj_lua PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    target_compile_options(kj-script PRIVATE -fno-sanitize-recover=all)
    # The sanitizer runtime needs far more memory and system calls. These builds test the code, not the sandbox.
    target_compile_definitions(kj-script PRIVATE KJ_SCRIPT_UNCONFINED=1)
endif()
