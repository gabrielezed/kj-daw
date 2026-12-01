cmake_minimum_required(VERSION 3.24)
project(KJ LANGUAGES C CXX)

include(FetchContent)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(raylib
    URL https://codeload.github.com/raysan5/raylib/tar.gz/c1ab645ca298a2801097931d1079b10ff7eb9df8
    URL_HASH SHA256=be3443c3fb97f7cbd18ae3f0ea2a73e6c1486128df33b639dce7e44070fc285d
)
FetchContent_MakeAvailable(raylib)

add_executable(kj src/main.cpp src/platform.cpp)
target_compile_features(kj PRIVATE cxx_std_20)
target_link_libraries(kj PRIVATE raylib comdlg32)

if(MINGW)
    target_link_options(kj PRIVATE -static)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(session_test tests/session.cpp)
    target_compile_features(session_test PRIVATE cxx_std_20)
    target_include_directories(session_test PRIVATE src)
    add_test(NAME session_audio COMMAND session_test)
endif()
