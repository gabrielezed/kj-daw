include(FetchContent)
FetchContent_Declare(Catch2
    URL https://codeload.github.com/catchorg/Catch2/tar.gz/refs/tags/v3.8.1
    URL_HASH SHA256=18b3f70ac80fccc340d8c6ff0f339b2ae64944782f8d2fca2bd705cf47cadb79
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
)
FetchContent_MakeAvailable(Catch2)
add_executable(kj-tests unit/core.cpp unit/audio_analysis.cpp)
kj_configure(kj-tests)
target_include_directories(kj-tests PRIVATE "${PROJECT_SOURCE_DIR}/modules/ui")
target_link_libraries(kj-tests PRIVATE Catch2::Catch2WithMain kj_api kj_audio kj_persistence Threads::Threads)
foreach(tier unit contract persistence audio)
    add_test(NAME ${tier} COMMAND kj-tests "[${tier}]")
    set_tests_properties(${tier} PROPERTIES LABELS "${tier}")
endforeach()

add_test(NAME headless-workflow
    COMMAND "${CMAKE_COMMAND}"
        "-DKJ=$<TARGET_FILE:kj-headless>"
        "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/integration/headless.cmake"
)
set_tests_properties(headless-workflow PROPERTIES LABELS "integration;audio;contract")
