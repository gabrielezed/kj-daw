# Zstandard for the compact history (ADR-119): pinned by SHA-256, single-threaded, without programs or legacy formats.
include(FetchContent)
FetchContent_Declare(Zstd
    URL https://github.com/facebook/zstd/releases/download/v1.6.0/zstd-1.6.0.tar.gz
    URL_HASH SHA256=2ba599ae2a257976278e7e71e998433a387bfd18aa7b78678229fd5d84f5e9b8
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
)
# The archive has no CMakeLists.txt at its root, so this only fetches it.
FetchContent_MakeAvailable(Zstd)
FetchContent_GetProperties(Zstd SOURCE_DIR KJ_ZSTD_SOURCE)
file(GLOB KJ_ZSTD_FILES "${KJ_ZSTD_SOURCE}/lib/common/*.c" "${KJ_ZSTD_SOURCE}/lib/compress/*.c"
    "${KJ_ZSTD_SOURCE}/lib/decompress/*.c")
add_library(kj_zstd STATIC ${KJ_ZSTD_FILES})
target_include_directories(kj_zstd SYSTEM PUBLIC "${KJ_ZSTD_SOURCE}/lib")
target_compile_definitions(kj_zstd PRIVATE ZSTD_DISABLE_ASM=1 ZSTD_LEGACY_SUPPORT=0)
if(MSVC)
    target_compile_options(kj_zstd PRIVATE /W0)
else()
    target_compile_options(kj_zstd PRIVATE -w)
endif()
