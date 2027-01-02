# CLAP headers for the Windows x64 desktop host (ADR-155). Headers only: KJ implements the host side itself.
include(FetchContent)
FetchContent_Declare(CLAP
    URL https://codeload.github.com/free-audio/clap/tar.gz/refs/tags/1.2.11
    URL_HASH SHA256=A107B95A7A3E2F5AED661F2774CD0D49E4E7F8E340C33819606A1101AA700A14
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    SOURCE_SUBDIR include
)
FetchContent_MakeAvailable(CLAP)
FetchContent_GetProperties(CLAP SOURCE_DIR KJ_CLAP_SOURCE)
add_library(kj_clap_headers INTERFACE)
target_include_directories(kj_clap_headers SYSTEM INTERFACE "${KJ_CLAP_SOURCE}/include")
