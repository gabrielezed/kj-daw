include(FetchContent)
FetchContent_Declare(Catch2
    URL https://codeload.github.com/catchorg/Catch2/tar.gz/refs/tags/v3.8.1
    URL_HASH SHA256=18b3f70ac80fccc340d8c6ff0f339b2ae64944782f8d2fca2bd705cf47cadb79
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
)
FetchContent_MakeAvailable(Catch2)
add_executable(kj-tests unit/core.cpp unit/audio_analysis.cpp unit/listening.cpp unit/listening_validation.cpp unit/sample_analysis.cpp unit/sample_fit.cpp unit/mix_graph.cpp unit/project_diff.cpp unit/combine.cpp unit/combine_variants.cpp unit/project_plan.cpp unit/timing.cpp unit/instruments.cpp unit/assets.cpp unit/mp3_gapless.cpp
    unit/sampler.cpp unit/patterns.cpp unit/editing.cpp unit/effects.cpp unit/compensation.cpp unit/automation.cpp unit/fades.cpp unit/history.cpp unit/items.cpp unit/coverage.cpp)
target_sources(kj-tests PRIVATE unit/device_reuse.cpp unit/item_placement.cpp)
target_sources(kj-tests PRIVATE unit/history_steps.cpp unit/moments.cpp unit/variant_switch.cpp unit/recording.cpp unit/disk_playback.cpp)
target_sources(kj-tests PRIVATE unit/device_load.cpp)
target_sources(kj-tests PRIVATE unit/mix_execution.cpp)
target_sources(kj-tests PRIVATE unit/mix_scheduler.cpp)
target_sources(kj-tests PRIVATE unit/mix_measure.cpp)
target_sources(kj-tests PRIVATE unit/mix_live_scheduler.cpp)
target_sources(kj-tests PRIVATE unit/history_pack.cpp)
# The history with a hook at each step of a write.
add_executable(kj-history-faults integration/history_faults.cpp
    ../modules/persistence/persistence.cpp ../modules/persistence/project_storage.cpp
    ../modules/persistence/history_pack.cpp ../modules/persistence/history_store.cpp)
kj_configure(kj-history-faults)
target_compile_definitions(kj-history-faults PRIVATE KJ_PERSISTENCE_TEST=1 KJ_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
target_include_directories(kj-history-faults PRIVATE ../modules/persistence/include)
target_link_libraries(kj-history-faults PRIVATE Catch2::Catch2WithMain kj_zstd kj_platform kj_media kj_project kj_compatibility)
add_test(NAME history-faults COMMAND kj-history-faults)
set_tests_properties(history-faults PROPERTIES LABELS "integration;persistence" TIMEOUT 120)
target_sources(kj-tests PRIVATE unit/sampler_stereo.cpp unit/sample_attacks.cpp)
target_sources(kj-tests PRIVATE unit/argument_errors.cpp unit/discovery_ranges.cpp unit/device_values.cpp unit/device_reader.cpp unit/presets.cpp unit/autosave.cpp)
target_sources(kj-tests PRIVATE unit/transient_validation.cpp)
target_sources(kj-tests PRIVATE unit/sample_library.cpp unit/sound_tags.cpp)
target_sources(kj-tests PRIVATE unit/dynamics_effects.cpp)
target_sources(kj-tests PRIVATE unit/midi_file.cpp unit/live_midi.cpp unit/midi_output.cpp unit/midi_take.cpp unit/request_notifications.cpp)
target_sources(kj-tests PRIVATE unit/effect_units.cpp unit/rhythm_effects.cpp unit/sidechain.cpp unit/sends.cpp unit/parent_tracks.cpp unit/polarity.cpp unit/effects_bypass.cpp unit/relations.cpp unit/part_variants.cpp unit/sound_variants.cpp unit/sound_settings.cpp unit/kept_audio.cpp unit/stretch.cpp unit/expression.cpp)
target_sources(kj-tests PRIVATE unit/markers.cpp unit/output_name.cpp unit/solo_listening.cpp unit/wave_export.cpp unit/track_export.cpp unit/version_export.cpp unit/channel_render.cpp unit/mix_comparison.cpp)
target_sources(kj-tests PRIVATE unit/render_options_tail.cpp)
target_sources(kj-tests PRIVATE unit/audio_export_formats.cpp)
target_sources(kj-tests PRIVATE unit/export_mono_loudness.cpp)
target_sources(kj-tests PRIVATE unit/export_loop.cpp)
target_sources(kj-tests PRIVATE unit/output_overwrite.cpp)
target_sources(kj-tests PRIVATE unit/wave_synth_params.cpp)
target_sources(kj-tests PRIVATE unit/wave_synth_tables.cpp)
target_sources(kj-tests PRIVATE unit/wave_synth_control.cpp)
target_sources(kj-tests PRIVATE unit/subnormal_guard.cpp)
target_sources(kj-tests PRIVATE unit/wave_synth_engine.cpp)
target_sources(kj-tests PRIVATE unit/wave_synth_kernels.cpp)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    # Measured at 9.6 with GCC on Linux; the limit allows 30 % more.
    add_test(NAME wave-synth-cost COMMAND kj-wave-synth-bench --check 12.5)
    set_tests_properties(wave-synth-cost PROPERTIES LABELS "audio" RUN_SERIAL ON)
endif()
target_sources(kj-tests PRIVATE unit/wave_synth_mod.cpp)
target_sources(kj-tests PRIVATE unit/device_labels.cpp)
target_sources(kj-tests PRIVATE unit/wave_synth_user_waves.cpp)
target_sources(kj-tests PRIVATE unit/wave_synth_midi_controls.cpp)
target_sources(kj-tests PRIVATE unit/instrument_automation.cpp unit/effect_host.cpp unit/compressor.cpp unit/limiter.cpp unit/multiband.cpp unit/equalizer.cpp unit/distortion.cpp unit/envelope.cpp unit/effect_notes.cpp unit/convolver.cpp unit/delay.cpp)
target_sources(kj-tests PRIVATE unit/instrument_automation.cpp unit/effect_host.cpp unit/compressor.cpp unit/limiter.cpp unit/multiband.cpp unit/equalizer.cpp unit/distortion.cpp unit/envelope.cpp unit/effect_notes.cpp unit/convolver.cpp unit/modulation.cpp)
target_sources(kj-tests PRIVATE unit/wave_synth_patches.cpp)
target_sources(kj-tests PRIVATE unit/drum.cpp unit/factory_levels.cpp)
target_sources(kj-tests PRIVATE unit/sample_analysis_pages.cpp)
target_sources(kj-tests PRIVATE unit/pitch_and_key_check.cpp)
target_sources(kj-tests PRIVATE unit/notes_key.cpp unit/piano_roll_key_check.cpp)
target_sources(kj-tests PRIVATE unit/sample_fit_rhythm_candidates.cpp)
target_sources(kj-tests PRIVATE unit/script_frames.cpp unit/script_run.cpp unit/script_project.cpp unit/script_runs.cpp unit/script_sandbox.cpp unit/script_listening.cpp unit/script_saving.cpp)
target_compile_definitions(kj-tests PRIVATE KJ_SCRIPT_PROGRAM="$<TARGET_FILE:kj-script>")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32)
    # Without kj_configure, because sanitizers need system calls that the sandbox forbids.
    add_executable(kj-sandbox-probe integration/sandbox_probe.cpp ../apps/script-host/sandbox.cpp)
    target_compile_features(kj-sandbox-probe PRIVATE cxx_std_20)
    set_target_properties(kj-sandbox-probe PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_definitions(kj-tests PRIVATE KJ_SANDBOX_PROBE="$<TARGET_FILE:kj-sandbox-probe>")
    add_dependencies(kj-tests kj-sandbox-probe)
    if(WIN32)
        target_link_libraries(kj-tests PRIVATE advapi32 userenv ws2_32)
    endif()
endif()
target_link_libraries(kj-tests PRIVATE kj_scripting)
add_dependencies(kj-tests kj-script)
kj_configure(kj-tests)
target_compile_definitions(kj-tests PRIVATE KJ_TEST_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    KJ_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
target_include_directories(kj-tests PRIVATE "${PROJECT_SOURCE_DIR}/modules/ui" "${PROJECT_SOURCE_DIR}/providers/native")
target_link_libraries(kj-tests PRIVATE Catch2::Catch2WithMain kj_api kj_audio kj_persistence kj_media kj_platform kj_media_services
    kj_application_devices kj_sampler kj_wave_synth kj_drum FLAC::FLAC kj_vorbis Ogg::ogg kj_mp3lame Threads::Threads)
# The two long tiers are split so that `ctest --parallel` can spread them over the cores. COST starts them first.
foreach(tier contract persistence)
    add_test(NAME ${tier} COMMAND kj-tests "[${tier}]")
    set_tests_properties(${tier} PROPERTIES LABELS "${tier}" COST 20)
endforeach()
set(KJ_TEST_SHARDS 8)
math(EXPR last_shard "${KJ_TEST_SHARDS} - 1")
foreach(tier unit audio)
    foreach(shard RANGE ${last_shard})
        add_test(NAME ${tier}-${shard} COMMAND kj-tests "[${tier}]" --shard-count ${KJ_TEST_SHARDS} --shard-index ${shard})
        set_tests_properties(${tier}-${shard} PROPERTIES LABELS "${tier}" COST 50)
    endforeach()
endforeach()
# A case without the tag of a tier would otherwise never run.
add_test(NAME untiered COMMAND kj-tests "~[contract]~[persistence]~[unit]~[audio]~[scripting]~[isolation]~[architecture]")
set_tests_properties(untiered PROPERTIES LABELS "unit" COST 20)

# These cases start processes and measure deadlines, so nothing else may compete for the cores.
add_test(NAME scripting COMMAND kj-tests "[scripting]")
set_tests_properties(scripting PROPERTIES LABELS "scripting;contract" RUN_SERIAL ON TIMEOUT 180)

add_library(kj_test_provider STATIC providers/test_provider.cpp providers/affine.cpp)
target_include_directories(kj_test_provider PUBLIC providers)
target_link_libraries(kj_test_provider PUBLIC kj_device_contracts)
kj_configure(kj_test_provider)
# Audit the optimized consumer without sanitizer runtime instrumentation.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_OBJDUMP)
    add_library(kj-isolation-rt OBJECT vst3/isolation_rt.cpp)
    target_link_libraries(kj-isolation-rt PRIVATE kj_device_contracts)
    kj_configure(kj-isolation-rt)
    target_compile_options(kj-isolation-rt PRIVATE -ffunction-sections)
    add_test(NAME isolation-callback-dependencies COMMAND "${CMAKE_COMMAND}"
        "-DOBJDUMP=${CMAKE_OBJDUMP}" "-DOBJECT=$<TARGET_OBJECTS:kj-isolation-rt>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/vst3/check_rt.cmake")
    set_tests_properties(isolation-callback-dependencies PROPERTIES LABELS "audio;vst3")
endif()
target_sources(kj-tests PRIVATE vst3/isolation_tests.cpp vst3/editor_protocol_tests.cpp)
add_test(NAME isolation-protocol COMMAND kj-tests "[isolation]")
set_tests_properties(isolation-protocol PROPERTIES LABELS "unit;vst3")
target_sources(kj-tests PRIVATE providers/provider_tests.cpp providers/processor_tests.cpp)
target_link_libraries(kj-tests PRIVATE kj_test_provider)

add_executable(kj-core-without-providers providers/core_without_providers.cpp)
kj_configure(kj-core-without-providers)
target_link_libraries(kj-core-without-providers PRIVATE kj_api kj_audio kj_persistence)
add_test(NAME core-without-providers COMMAND kj-core-without-providers)
add_test(NAME device-provider-extensibility COMMAND kj-tests "[architecture]")
set_tests_properties(core-without-providers device-provider-extensibility PROPERTIES LABELS "architecture;contract")
# Its processor lifecycle cases wait on wall-clock deadlines, so nothing else may compete for the cores.
set_tests_properties(device-provider-extensibility PROPERTIES RUN_SERIAL ON)

add_test(NAME headless-workflow
    COMMAND "${CMAKE_COMMAND}"
        "-DKJ=$<TARGET_FILE:kj-headless>"
        "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/integration/headless.cmake"
)
set_tests_properties(headless-workflow PROPERTIES LABELS "integration;audio;contract" COST 90)

add_test(NAME headless-overwrite
    COMMAND "${CMAKE_COMMAND}"
        "-DKJ=$<TARGET_FILE:kj-headless>"
        "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/integration/headless-overwrite.cmake"
)
set_tests_properties(headless-overwrite PROPERTIES LABELS "integration;persistence;contract" TIMEOUT 120)

add_test(NAME headless-delivery
    COMMAND "${CMAKE_COMMAND}"
        "-DKJ=$<TARGET_FILE:kj-headless>"
        "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/integration/headless-delivery.cmake"
)
set_tests_properties(headless-delivery PROPERTIES LABELS "integration;audio;contract" TIMEOUT 180)

add_test(NAME headless-loop
    COMMAND "${CMAKE_COMMAND}"
        "-DKJ=$<TARGET_FILE:kj-headless>"
        "-DLOOP_LUA=${PROJECT_SOURCE_DIR}/skills/kj-headless/examples/loop.lua"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/integration/headless-loop.cmake"
)
set_tests_properties(headless-loop PROPERTIES LABELS "integration;audio;contract" TIMEOUT 180)

add_test(NAME headless-batch
    COMMAND "${CMAKE_COMMAND}"
        "-DKJ=$<TARGET_FILE:kj-headless>"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/integration/headless-batch.cmake"
)
set_tests_properties(headless-batch PROPERTIES LABELS "integration;audio;contract" TIMEOUT 180)

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME desktop-text-encoding COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/integration/ui_text.py" "${PROJECT_SOURCE_DIR}")
    set_tests_properties(desktop-text-encoding PROPERTIES LABELS "unit")
    find_program(KJ_FFMPEG_EXECUTABLE NAMES ffmpeg)
    if(KJ_FFMPEG_EXECUTABLE)
        add_test(NAME headless-loudness-meter COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/headless_loudness_meter.py"
            "$<TARGET_FILE:kj-headless>" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/evening-study.kj"
            "${CMAKE_CURRENT_BINARY_DIR}/loudness-meter" "${KJ_FFMPEG_EXECUTABLE}")
        set_tests_properties(headless-loudness-meter PROPERTIES LABELS "integration;audio" TIMEOUT 120)
    endif()
    add_test(NAME routing-workflow COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/generate_routing.py" "$<TARGET_FILE:kj-headless>")
    set_tests_properties(routing-workflow PROPERTIES LABELS "audio;integration")
    add_test(NAME a-cappella-workflow COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/integration/a_cappella.py" "$<TARGET_FILE:kj-headless>")
    set_tests_properties(a-cappella-workflow PROPERTIES LABELS "audio;integration" TIMEOUT 600 COST 80)
    add_executable(kj-export-probe integration/export_probe.cpp)
    kj_configure(kj-export-probe)
    target_link_libraries(kj-export-probe PRIVATE kj_audio kj_persistence kj_platform kj_application_devices Threads::Threads)
    add_test(NAME long-form-export-workflow COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/integration/long_form_export.py" "$<TARGET_FILE:kj-headless>"
        "$<TARGET_FILE:kj-export-probe>" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    set_tests_properties(long-form-export-workflow PROPERTIES LABELS "audio;integration" TIMEOUT 300 COST 100)

    add_executable(kj-autosave-probe integration/autosave_probe.cpp)
    kj_configure(kj-autosave-probe)
    target_link_libraries(kj-autosave-probe PRIVATE kj_commands kj_persistence kj_media)
    add_test(NAME autosave-process-kill COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/integration/autosave_kill.py" "$<TARGET_FILE:kj-headless>" "$<TARGET_FILE:kj-autosave-probe>")
    set_tests_properties(autosave-process-kill PROPERTIES LABELS "integration;persistence" TIMEOUT 120)

    add_executable(kj-timing-probe integration/timing_probe.cpp)
    kj_configure(kj-timing-probe)
    target_link_libraries(kj-timing-probe PRIVATE kj_audio kj_persistence kj_application_devices)
    add_test(NAME timing-rational-oracle COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/integration/timing_oracle.py" "$<TARGET_FILE:kj-timing-probe>")
    set_tests_properties(timing-rational-oracle PROPERTIES LABELS "unit;audio" TIMEOUT 90)

    add_test(NAME headless-batch-cancel COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/integration/headless_batch_cancel.py" "$<TARGET_FILE:kj-headless>" "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(headless-batch-cancel PROPERTIES LABELS "integration;audio" TIMEOUT 120)
endif()

if(WIN32)
    find_program(KJ_RECOVERY_PWSH pwsh)
    if(KJ_RECOVERY_PWSH)
        # Compile fault checkpoints into this process only. Shipping library entry points remain identical.
        add_executable(kj-storage-faults integration/storage_faults.cpp
            ../modules/persistence/persistence.cpp ../modules/persistence/project_storage.cpp
            ../modules/persistence/preset_library.cpp
            ../modules/persistence/history_pack.cpp ../modules/persistence/history_store.cpp)
        kj_configure(kj-storage-faults)
        target_compile_definitions(kj-storage-faults PRIVATE KJ_PERSISTENCE_TEST=1)
        target_include_directories(kj-storage-faults PRIVATE
            ../modules/persistence/include ../modules/ui)
        target_link_libraries(kj-storage-faults PRIVATE kj_zstd kj_platform kj_media kj_commands kj_compatibility kj_application_devices
            kj_media_services)
        add_test(NAME storage-process-recovery COMMAND "${KJ_RECOVERY_PWSH}" -NoProfile -File
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/storage-recovery.ps1"
            -Headless "$<TARGET_FILE:kj-headless>" -Faults "$<TARGET_FILE:kj-storage-faults>"
            -Fixture "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/evening-study.kj"
            -PatternFixture "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/yard-signal/yard-signal.kj"
            -Work "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(storage-process-recovery PROPERTIES LABELS "integration;persistence" TIMEOUT 90)
    endif()
endif()
