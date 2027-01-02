cmake_minimum_required(VERSION 3.24)
project(KJ VERSION 0.1.0 LANGUAGES C CXX)
set(KJ_PRODUCT_VERSION "${PROJECT_VERSION}-alpha.6")

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
option(KJ_WARNINGS_AS_ERRORS "Treat first-party warnings as errors" OFF)
option(KJ_SANITIZERS "Enable ASan and UBSan with Linux GCC or Clang" OFF)
option(KJ_TSAN "Enable ThreadSanitizer with Linux GCC or Clang" OFF)
option(KJ_CLANG_TIDY "Run clang-tidy on first-party code" OFF)
option(KJ_BUILD_DESKTOP "Build the JUCE desktop workspace" OFF)
option(KJ_STATIC_RUNTIME "Link the C and C++ runtime statically for a self-contained package" OFF)
if(KJ_STATIC_RUNTIME AND MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(KJ_SANITIZERS AND KJ_TSAN)
    message(FATAL_ERROR "KJ_SANITIZERS and KJ_TSAN cannot be enabled together")
endif()
if((KJ_SANITIZERS OR KJ_TSAN) AND (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
   NOT CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|GNU)$"))
    message(FATAL_ERROR "KJ_SANITIZERS and KJ_TSAN require Linux with Clang or GCC")
endif()
if(KJ_SANITIZERS)
    # GNU ld needs over 13 GB to link the sanitized tests, and lld about 2 GB. Ubuntu may install it with a version only,
    # while the compiler looks for ld.lld, so it gets a folder with that name.
    find_program(KJ_LLD_EXE NAMES ld.lld ld.lld-20 ld.lld-19 ld.lld-18 ld.lld-17 ld.lld-16)
    if(KJ_LLD_EXE)
        file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/linker")
        file(CREATE_LINK "${KJ_LLD_EXE}" "${CMAKE_BINARY_DIR}/linker/ld.lld" SYMBOLIC)
        add_link_options(-fuse-ld=lld "-B${CMAKE_BINARY_DIR}/linker")
    else()
        message(WARNING "lld is not installed, so linking the sanitized tests needs over 13 GB of memory")
    endif()
endif()
if(KJ_CLANG_TIDY)
    find_program(KJ_CLANG_TIDY_EXE clang-tidy REQUIRED)
endif()

set(KJ_NATIVE_PROVIDERS reference_sine poly_synth sampler drive mix compressor limiter equalizer distortion step_gate wave_synth multiband drum envelope convolver modulation)
list(JOIN KJ_NATIVE_PROVIDERS "|" KJ_PROVIDER_PATTERN)

function(kj_configure target)
    target_compile_features(${target} PUBLIC cxx_std_20)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /bigobj)
        if(KJ_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
        if(KJ_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            # Symbols that hold a command spell out the whole command list. Linking that debug data took over 16 GB.
            target_compile_options(${target} PRIVATE $<$<CONFIG:Debug>:-gsplit-dwarf>)
        endif()
    endif()
    if(KJ_SANITIZERS)
        # Line tables are enough for sanitizer reports. Full debug information takes up to 5 GB for one file.
        target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -g1)
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
    if(KJ_TSAN)
        target_compile_options(${target} PRIVATE -fsanitize=thread -fno-omit-frame-pointer -g1)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            # GCC warns that libstdc++ atomic_thread_fence is not instrumented by TSan.
            target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-Wno-error=tsan>")
        endif()
        target_link_options(${target} PRIVATE -fsanitize=thread)
    endif()
    if((KJ_SANITIZERS OR KJ_TSAN) AND CMAKE_BUILD_TYPE STREQUAL "Debug" AND
       target MATCHES "^kj_(signal|audio|${KJ_PROVIDER_PATTERN})$")
        # Signal processing dominates the sanitizer run. Optimizing only these libraries keeps the checks and
        # makes the tests over twice as fast; api.cpp and the tests take far too long to compile this way.
        target_compile_options(${target} PRIVATE -O1)
    endif()
    if(KJ_CLANG_TIDY)
        set_property(TARGET ${target} PROPERTY CXX_CLANG_TIDY "${KJ_CLANG_TIDY_EXE}")
    endif()
endfunction()

function(kj_module name)
    add_library(kj_${name} STATIC ${ARGN})
    target_include_directories(kj_${name} PUBLIC "modules/${name}/include")
    kj_configure(kj_${name})
endfunction()

find_package(Threads REQUIRED)
include(cmake/KJAudioCodecs.cmake)
include(cmake/KJZstandard.cmake)
kj_module(foundation modules/foundation/foundation.cpp modules/foundation/records.cpp)
kj_module(device_contracts modules/device_contracts/devices.cpp modules/device_contracts/display_text.cpp)
kj_module(compatibility modules/compatibility/legacy_instruments.cpp)
kj_module(project modules/project/project.cpp modules/project/timing.cpp modules/project/assets.cpp
    modules/project/project_diff.cpp modules/project/part_contents.cpp)
kj_module(commands modules/commands/session.cpp modules/commands/midi_edit.cpp modules/commands/rendered_audio.cpp modules/commands/item_instrument.cpp modules/commands/part_versions.cpp modules/commands/sound_versions.cpp modules/commands/song_versions.cpp modules/commands/sound_settings.cpp)
kj_module(api modules/api/api.cpp modules/api/key_check.cpp modules/api/notes_key.cpp modules/api/queries.cpp modules/api/legacy_device_api.cpp modules/api/combine.cpp modules/api/combine_versions.cpp modules/api/json.cpp modules/api/project_plan.cpp modules/api/midi_file.cpp)
kj_module(signal modules/signal/sample_signal.cpp modules/signal/sample_notes.cpp modules/signal/sample_key.cpp modules/signal/sample_music.cpp modules/signal/sample_attacks.cpp modules/signal/sample_tempo.cpp modules/signal/sample_scales.cpp modules/signal/sample_fit.cpp modules/signal/sample_pair.cpp modules/signal/sample_phase.cpp modules/signal/sample_analysis.cpp modules/signal/sound_class.cpp modules/signal/sound_tags.cpp modules/signal/spectrum.cpp)
kj_module(platform modules/platform/atomic_file.cpp modules/platform/output_name.cpp modules/platform/memory_budget.cpp modules/platform/scratch_file.cpp modules/platform/project_file.cpp modules/platform/child_process.cpp modules/platform/thread_priority.cpp)
kj_module(script_protocol modules/script_protocol/script_frames.cpp)
kj_module(scripting modules/scripting/script_run.cpp modules/scripting/script_project.cpp modules/scripting/script_listening.cpp modules/scripting/script_runs.cpp modules/scripting/annotations.cpp)
kj_module(media modules/media/asset_media.cpp modules/media/sha256.cpp modules/media/mp3_gapless.cpp)
kj_module(persistence modules/persistence/persistence.cpp modules/persistence/project_storage.cpp modules/persistence/preset_library.cpp modules/persistence/sample_library.cpp modules/persistence/library_tags.cpp modules/persistence/autosave.cpp modules/persistence/history_pack.cpp modules/persistence/history_store.cpp)
kj_module(audio modules/audio/midi_sender.cpp modules/audio/processor_domain.cpp modules/audio/render.cpp modules/audio/playback.cpp modules/audio/mix_pool.cpp modules/audio/audio_encoder.cpp modules/audio/wave_export.cpp modules/audio/track_export.cpp modules/audio/version_export.cpp
    modules/audio/analysis.cpp modules/audio/audio_jobs.cpp modules/audio/channel_render.cpp modules/audio/mix_comparison.cpp modules/audio/fit.cpp modules/audio/pair_measurement.cpp modules/audio/phase.cpp modules/audio/phase_json.cpp modules/audio/listening.cpp modules/audio/listening_table.cpp modules/audio/stretch.cpp modules/audio/mix_graph.cpp modules/audio/recording.cpp modules/audio/disk_playback.cpp modules/audio/latency_probe.cpp modules/audio/metronome.cpp modules/audio/midi_take.cpp modules/audio/monitoring.cpp providers/analysis/transients.cpp providers/analysis/onsets.cpp)
target_link_libraries(kj_device_contracts PUBLIC kj_foundation)
target_link_libraries(kj_signal PUBLIC kj_foundation)
target_link_libraries(kj_compatibility PUBLIC kj_device_contracts)
target_link_libraries(kj_project PUBLIC kj_device_contracts)
target_link_libraries(kj_commands PUBLIC kj_project PRIVATE Threads::Threads)
target_link_libraries(kj_api PUBLIC kj_commands kj_signal PRIVATE kj_compatibility)
target_link_libraries(kj_platform PRIVATE kj_foundation Threads::Threads)
if(WIN32)
    if(KJ_BUILD_DESKTOP)
        target_sources(kj_platform PRIVATE modules/platform/local_pipe.cpp)
        target_link_libraries(kj_platform PRIVATE bcrypt)
    endif()
    target_link_libraries(kj_platform PRIVATE advapi32 userenv)
endif()
target_link_libraries(kj_script_protocol PUBLIC kj_foundation)
target_link_libraries(kj_scripting PUBLIC kj_script_protocol kj_api PRIVATE kj_audio kj_platform Threads::Threads)
target_link_libraries(kj_media PUBLIC kj_project PRIVATE kj_platform Threads::Threads)
target_link_libraries(kj_persistence PUBLIC kj_project kj_media kj_signal PRIVATE kj_platform kj_compatibility kj_zstd Threads::Threads)
target_include_directories(kj_audio SYSTEM PRIVATE third_party/signalsmith-stretch)
target_link_libraries(kj_audio PUBLIC kj_project kj_signal PRIVATE kj_platform Threads::Threads FLAC::FLAC kj_vorbis Ogg::ogg kj_mp3lame)

foreach(provider ${KJ_NATIVE_PROVIDERS})
    add_library(kj_${provider} STATIC providers/native/${provider}/${provider}.cpp)
    target_include_directories(kj_${provider} PUBLIC providers/native/${provider}/include)
    target_link_libraries(kj_${provider} PUBLIC kj_device_contracts)
    kj_configure(kj_${provider})
endforeach()
target_link_libraries(kj_sampler PRIVATE kj_signal)
target_link_libraries(kj_convolver PRIVATE Threads::Threads)
target_sources(kj_mix PRIVATE providers/native/mix/delay.cpp)
target_sources(kj_wave_synth PRIVATE providers/native/wave_synth/parameters.cpp providers/native/wave_synth/tables.cpp
    providers/native/wave_synth/control.cpp providers/native/wave_synth/engine.cpp providers/native/wave_synth/user_waves.cpp
    providers/native/wave_synth/patches.cpp)
target_sources(kj_drum PRIVATE providers/native/drum/engine.cpp providers/native/drum/sounds.cpp providers/native/drum/tuning.cpp)
target_sources(kj_multiband PRIVATE providers/native/multiband/engine.cpp)
add_library(kj_application_devices STATIC apps/composition/devices.cpp)
target_include_directories(kj_application_devices PUBLIC apps/composition/include)
target_link_libraries(kj_application_devices PUBLIC kj_device_contracts PRIVATE kj_reference_sine kj_poly_synth kj_sampler kj_drive kj_mix kj_compressor kj_limiter kj_equalizer kj_distortion kj_step_gate kj_wave_synth kj_multiband kj_drum kj_envelope kj_convolver kj_modulation)
kj_configure(kj_application_devices)
add_library(kj_media_services STATIC apps/composition/media_services.cpp)
target_include_directories(kj_media_services PUBLIC apps/composition/include)
target_link_libraries(kj_media_services PUBLIC kj_commands kj_persistence PRIVATE kj_audio kj_media)
kj_configure(kj_media_services)

add_executable(kj-headless apps/headless/main.cpp)
kj_configure(kj-headless)
target_compile_definitions(kj-headless PRIVATE KJ_VERSION="${KJ_PRODUCT_VERSION}")
target_link_libraries(kj-headless PRIVATE kj_api kj_persistence kj_media kj_audio kj_platform kj_application_devices kj_media_services kj_scripting)
if(MINGW)
    target_link_options(kj-headless PRIVATE -municode)
endif()

add_executable(kj-midi-input-bench EXCLUDE_FROM_ALL benchmarks/midi_input.cpp)
kj_configure(kj-midi-input-bench)
target_link_libraries(kj-midi-input-bench PRIVATE kj_audio Threads::Threads)

add_executable(kj-wave-synth-bench benchmarks/wave_synth_bench.cpp)
kj_configure(kj-wave-synth-bench)
target_include_directories(kj-wave-synth-bench PRIVATE "${PROJECT_SOURCE_DIR}/providers/native")
target_link_libraries(kj-wave-synth-bench PRIVATE kj_wave_synth kj_poly_synth kj_device_contracts)

add_executable(kj-phase-bench EXCLUDE_FROM_ALL benchmarks/phase_evidence.cpp)
kj_configure(kj-phase-bench)
target_link_libraries(kj-phase-bench PRIVATE kj_audio kj_media kj_project kj_signal kj_platform kj_foundation Threads::Threads)
if(WIN32)
    target_link_libraries(kj-phase-bench PRIVATE psapi)
endif()

include(cmake/KJScriptHost.cmake)

if(KJ_STATIC_RUNTIME)
    if(MINGW)
        target_link_options(kj-headless PRIVATE -static)
    elseif(UNIX AND NOT APPLE)
        target_link_options(kj-headless PRIVATE -static-libstdc++ -static-libgcc)
        target_link_options(kj-script PRIVATE -static-libstdc++ -static-libgcc)
    endif()
endif()
add_dependencies(kj-headless kj-script)
# The notices of code compiled into kj-headless travel with it.
add_custom_command(TARGET kj-headless POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${PROJECT_SOURCE_DIR}/third_party/signalsmith-stretch/licenses"
            "$<TARGET_FILE_DIR:kj-headless>/licenses/signalsmith"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:kj-headless>/licenses/xiph"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_OGG_SOURCE}/COPYING"
            "$<TARGET_FILE_DIR:kj-headless>/licenses/xiph/ogg-COPYING.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_VORBIS_SOURCE}/COPYING"
            "$<TARGET_FILE_DIR:kj-headless>/licenses/xiph/vorbis-COPYING.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_FLAC_SOURCE}/COPYING.Xiph"
            "$<TARGET_FILE_DIR:kj-headless>/licenses/xiph/flac-COPYING.Xiph.txt"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:kj-headless>/licenses/zstd"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_ZSTD_SOURCE}/LICENSE"
            "$<TARGET_FILE_DIR:kj-headless>/licenses/zstd/LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:kj-headless>/licenses/lame"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_LAME_SOURCE}/COPYING"
            "$<TARGET_FILE_DIR:kj-headless>/licenses/lame/COPYING.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_LAME_SOURCE}/LICENSE"
            "$<TARGET_FILE_DIR:kj-headless>/licenses/lame/LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:kj-headless>/licenses/lua"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PROJECT_SOURCE_DIR}/third_party/lua/LICENSE.txt"
            "$<TARGET_FILE_DIR:kj-headless>/licenses/lua/LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PROJECT_SOURCE_DIR}/LICENSE"
            "$<TARGET_FILE_DIR:kj-headless>/LICENSE"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
            "$<TARGET_FILE_DIR:kj-headless>/THIRD_PARTY_NOTICES.md" VERBATIM)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

if(KJ_BUILD_DESKTOP)
    include(cmake/KJDesktop.cmake)
endif()
include(cmake/ExtensionBoundaries.cmake)
