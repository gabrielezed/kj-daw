# Audio export codecs (ADR-111): reference Xiph libraries pinned by SHA-256 and built statically without CLI programs.
include(FetchContent)

if(DEFINED BUILD_TESTING)
    set(_kj_codecs_had_build_testing TRUE)
    set(_kj_codecs_saved_build_testing "${BUILD_TESTING}")
else()
    set(_kj_codecs_had_build_testing FALSE)
endif()
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

# libogg 1.3.6 (BSD-3-Clause)
set(INSTALL_DOCS OFF CACHE BOOL "" FORCE)
set(INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(INSTALL_CMAKE_PACKAGE_MODULE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(Ogg
    URL https://codeload.github.com/xiph/ogg/tar.gz/refs/tags/v1.3.6
    URL_HASH SHA256=95b643da661155d79db9de2fca55daed3a8d491039829def246aacb3d9201c81
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
)
FetchContent_MakeAvailable(Ogg)
FetchContent_GetProperties(Ogg SOURCE_DIR KJ_OGG_SOURCE)
if(TARGET ogg)
    if(MSVC)
        target_compile_options(ogg PRIVATE /W0)
    else()
        target_compile_options(ogg PRIVATE -w)
    endif()
endif()

# libvorbis 1.3.7 (BSD-3-Clause). Upstream CMakeLists.txt predates CMake 3.5, so we strip it and build the library directly.
FetchContent_Declare(Vorbis
    URL https://codeload.github.com/xiph/vorbis/tar.gz/refs/tags/v1.3.7
    URL_HASH SHA256=270c76933d0934e42c5ee0a54a36280e2d87af1de3cc3e584806357e237afd13
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    PATCH_COMMAND "${CMAKE_COMMAND}" -E rm -f CMakeLists.txt
)
FetchContent_MakeAvailable(Vorbis)
FetchContent_GetProperties(Vorbis SOURCE_DIR KJ_VORBIS_SOURCE)

set(KJ_VORBIS_FILES)
foreach(file mdct smallft block envelope window lsp lpc analysis synthesis psy info floor1 floor0 res0 mapping0
        registry codebook sharedbook lookup bitrate vorbisenc vorbisfile)
    list(APPEND KJ_VORBIS_FILES "${KJ_VORBIS_SOURCE}/lib/${file}.c")
endforeach()
add_library(kj_vorbis STATIC ${KJ_VORBIS_FILES})
target_include_directories(kj_vorbis SYSTEM PUBLIC "${KJ_VORBIS_SOURCE}/include")
target_include_directories(kj_vorbis PRIVATE "${KJ_VORBIS_SOURCE}/lib")
target_link_libraries(kj_vorbis PUBLIC Ogg::ogg)
if(UNIX)
    target_link_libraries(kj_vorbis PUBLIC m)
endif()
if(MSVC)
    target_compile_definitions(kj_vorbis PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
    target_compile_options(kj_vorbis PRIVATE /W0)
else()
    target_compile_options(kj_vorbis PRIVATE -w)
endif()

# libFLAC 1.5.0 (BSD-3-Clause in COPYING.Xiph)
set(BUILD_CXXLIBS OFF CACHE BOOL "" FORCE)
set(BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(INSTALL_MANPAGES OFF CACHE BOOL "" FORCE)
set(INSTALL_PKGCONFIG_MODULES OFF CACHE BOOL "" FORCE)
set(INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(WITH_OGG OFF CACHE BOOL "" FORCE)
set(ENABLE_MULTITHREADING OFF CACHE BOOL "" FORCE)
set(WITH_FORTIFY_SOURCE OFF CACHE BOOL "" FORCE)
set(WITH_STACK_PROTECTOR OFF CACHE BOOL "" FORCE)
FetchContent_Declare(FLAC
    URL https://codeload.github.com/xiph/flac/tar.gz/refs/tags/1.5.0
    URL_HASH SHA256=aea54ed186ad07a34750399cb27fc216a2b62d0ffcd6dc2e3064a3518c3146f8
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
)
FetchContent_MakeAvailable(FLAC)
FetchContent_GetProperties(FLAC SOURCE_DIR KJ_FLAC_SOURCE)
if(TARGET FLAC)
    if(MSVC)
        target_compile_options(FLAC PRIVATE /W0)
    else()
        target_compile_options(FLAC PRIVATE -w)
    endif()
endif()

# libmp3lame 3.100 (LGPL-2.0-or-later). Built statically from libmp3lame + mpglib without the CLI frontend.
FetchContent_Declare(Lame
    URL https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz
    URL_HASH SHA256=ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
)
FetchContent_MakeAvailable(Lame)
FetchContent_GetProperties(Lame SOURCE_DIR KJ_LAME_SOURCE)

set(KJ_LAME_CONFIG_DIR "${CMAKE_CURRENT_BINARY_DIR}/lame-config")
file(MAKE_DIRECTORY "${KJ_LAME_CONFIG_DIR}")
file(WRITE "${KJ_LAME_CONFIG_DIR}/config.h"
"#ifndef KJ_LAME_CONFIG_H
#define KJ_LAME_CONFIG_H
#include <stdint.h>
#define STDC_HEADERS 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_LIMITS_H 1
#define HAVE_STRCHR 1
#define HAVE_MEMCPY 1
#define HAVE_MPGLIB 1
#define DECODE_ON_THE_FLY 1
#define USE_FAST_LOG 1
#define PACKAGE \"lame\"
#define PROTOTYPES 1
#define LAME_LIBRARY_BUILD 1
typedef float ieee754_float32_t;
typedef double ieee754_float64_t;
typedef long double ieee854_float80_t;
#endif
")

set(KJ_LAME_FILES)
foreach(file VbrTag bitstream encoder fft gain_analysis id3tag lame newmdct presets psymodel quantize quantize_pvt
        reservoir set_get tables takehiro util vbrquantize version mpglib_interface)
    list(APPEND KJ_LAME_FILES "${KJ_LAME_SOURCE}/libmp3lame/${file}.c")
endforeach()
foreach(file common dct64_i386 decode_i386 interface layer1 layer2 layer3 tabinit)
    list(APPEND KJ_LAME_FILES "${KJ_LAME_SOURCE}/mpglib/${file}.c")
endforeach()
add_library(kj_mp3lame STATIC ${KJ_LAME_FILES})
target_include_directories(kj_mp3lame SYSTEM PUBLIC "${KJ_LAME_SOURCE}/include")
target_include_directories(kj_mp3lame PRIVATE "${KJ_LAME_CONFIG_DIR}" "${KJ_LAME_SOURCE}/libmp3lame" "${KJ_LAME_SOURCE}/mpglib")
target_compile_definitions(kj_mp3lame PRIVATE HAVE_CONFIG_H=1)
if(UNIX)
    target_link_libraries(kj_mp3lame PUBLIC m)
endif()
if(MSVC)
    target_compile_definitions(kj_mp3lame PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
    target_compile_options(kj_mp3lame PRIVATE /W0)
else()
    target_compile_options(kj_mp3lame PRIVATE -w)
endif()

if(_kj_codecs_had_build_testing)
    set(BUILD_TESTING "${_kj_codecs_saved_build_testing}" CACHE BOOL "Build the testing tree." FORCE)
else()
    unset(BUILD_TESTING CACHE)
endif()
