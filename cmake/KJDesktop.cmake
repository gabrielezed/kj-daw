if(MINGW)
    message(FATAL_ERROR "JUCE 8.0.13 requires a supported Windows compiler. Configure a separate desktop preset with MSVC.")
endif()
enable_language(C)
include(FetchContent)
FetchContent_Declare(JUCE
    URL https://codeload.github.com/juce-framework/JUCE/tar.gz/refs/tags/8.0.13
    URL_HASH SHA256=6aedfcaf2474f6a1d841081f12a21e03035e4c39da5805d0c2b51d05da1373b7
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
)
FetchContent_MakeAvailable(JUCE)

# AUDIO-003 device systems. JUCE provides WASAPI (shared, exclusive and low latency) and DirectSound on Windows
# and ALSA on Linux. ASIO, including ASIO4ALL and vendor drivers, uses the ASIO SDK headers bundled with JUCE
# under their GPLv3 option (ADR-033). JACK is enabled when its headers are installed; libjack loads at run time.
option(KJ_AUDIO_ASIO "Enable ASIO audio devices on Windows" ON)
set(KJ_JUCE_ASIO 0)
if(WIN32 AND KJ_AUDIO_ASIO)
    set(KJ_JUCE_ASIO 1)
endif()
set(KJ_JUCE_JACK 0)
if(UNIX AND NOT APPLE)
    include(CheckIncludeFile)
    check_include_file(jack/jack.h KJ_HAVE_JACK)
    if(KJ_HAVE_JACK)
        set(KJ_JUCE_JACK 1)
    endif()
endif()

find_package(Git QUIET)
set(identity "${CMAKE_CURRENT_BINARY_DIR}/generated/kj_build_identity.hpp")
add_custom_target(kj-desktop-identity
    COMMAND "${CMAKE_COMMAND}" "-DGIT=${GIT_EXECUTABLE}" "-DSOURCE=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT=${identity}" -P "${PROJECT_SOURCE_DIR}/cmake/DesktopBuildIdentity.cmake"
    BYPRODUCTS "${identity}"
    VERBATIM
)
juce_add_gui_app(kj-desktop PRODUCT_NAME "KJ" COMPANY_NAME "KJ"
    ICON_BIG "${PROJECT_SOURCE_DIR}/apps/desktop/assets/kj-icon.svg"
    ICON_SMALL "${PROJECT_SOURCE_DIR}/apps/desktop/assets/kj-icon-small.svg")
add_dependencies(kj-desktop kj-desktop-identity)
target_include_directories(kj-desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(kj-desktop PRIVATE KJ_BUILD_CONFIGURATION="$<CONFIG>" KJ_VERSION="${KJ_PRODUCT_VERSION}")
target_compile_features(kj-desktop PRIVATE cxx_std_20)
target_compile_definitions(kj-desktop PRIVATE JUCE_ASIO=${KJ_JUCE_ASIO} JUCE_JACK=${KJ_JUCE_JACK} JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0 JUCE_USE_MP3AUDIOFORMAT=1)
target_include_directories(kj-desktop PRIVATE "${PROJECT_SOURCE_DIR}/modules/ui" "${PROJECT_SOURCE_DIR}/providers/native")
set(KJ_DESKTOP_SOURCES
    "${PROJECT_SOURCE_DIR}/apps/desktop/main.cpp"
    "${PROJECT_SOURCE_DIR}/apps/desktop/panels.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/compressor/panel/compressor_panel.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/convolver/panel/convolver_panel.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/distortion/panel/distortion_panel.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/drum/panel/drum_panel.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/envelope/panel/envelope_panel.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/equalizer/panel/equalizer_panel.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/limiter/panel/limiter_panel.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/mix/panel/delay_panel.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/modulation/panel/modulation_panel.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/multiband/panel/multiband_panel.cpp"
    "${PROJECT_SOURCE_DIR}/providers/native/wave_synth/panel/wave_panel.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementPatterns.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementTiming.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementVariants.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/VariantTray.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementSections.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementAutomation.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/core/FloatingWindow.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/patterns/ChannelRack.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/workspace/Opening.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/workspace/Workspace.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/workspace/WorkspaceCompare.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/workspace/WorkspaceRecording.cpp"
)
target_sources(kj-desktop PRIVATE ${KJ_DESKTOP_SOURCES})
if(MSVC)
    set_source_files_properties(${KJ_DESKTOP_SOURCES} PROPERTIES COMPILE_OPTIONS "/W4;/utf-8")
endif()
target_link_libraries(kj-desktop PRIVATE kj_api kj_persistence kj_media kj_audio kj_platform kj_application_devices kj_media_services kj_scripting
    juce::juce_gui_basics juce::juce_audio_devices juce::juce_audio_formats
)
# Scripts run in their own program, which KJ starts from its own folder.
add_dependencies(kj-desktop kj-script)
add_custom_command(TARGET kj-desktop POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:kj-script>" "$<TARGET_FILE_DIR:kj-desktop>" VERBATIM)
if(WIN32)
    target_sources(kj-desktop PRIVATE
        "${PROJECT_SOURCE_DIR}/modules/ui/core/LiveSession.cpp"
        "${PROJECT_SOURCE_DIR}/modules/ui/core/WindowsNotifier.cpp")
    if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|amd64|x86_64")
        include(cmake/KJClap.cmake)
        add_library(kj_vst3_adapter OBJECT
            "${PROJECT_SOURCE_DIR}/providers/vst3/host.cpp"
            "${PROJECT_SOURCE_DIR}/providers/vst3/effect_host.cpp"
            "${PROJECT_SOURCE_DIR}/providers/vst3/editor_window.cpp"
            "${PROJECT_SOURCE_DIR}/providers/vst3/scanner.cpp")
        target_compile_features(kj_vst3_adapter PRIVATE cxx_std_20)
        # JUCE's module implementation sources are linked once by the desktop composition.
        get_target_property(KJ_JUCE_INCLUDES juce::juce_audio_processors INTERFACE_INCLUDE_DIRECTORIES)
        target_include_directories(kj_vst3_adapter PRIVATE ${KJ_JUCE_INCLUDES})
        target_compile_definitions(kj_vst3_adapter PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
            JUCE_PLUGINHOST_VST3=1 JUCE_ASIO=${KJ_JUCE_ASIO} JUCE_JACK=${KJ_JUCE_JACK} JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0 NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(kj_vst3_adapter PRIVATE kj_device_contracts)
        add_library(kj_plugin_common OBJECT
            "${PROJECT_SOURCE_DIR}/providers/common/editor_session.cpp"
            "${PROJECT_SOURCE_DIR}/providers/common/remote_host.cpp")
        target_compile_features(kj_plugin_common PRIVATE cxx_std_20)
        target_include_directories(kj_plugin_common PRIVATE ${KJ_JUCE_INCLUDES})
        target_compile_definitions(kj_plugin_common PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
            JUCE_ASIO=${KJ_JUCE_ASIO} JUCE_JACK=${KJ_JUCE_JACK} JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0 NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(kj_plugin_common PRIVATE kj_device_contracts)
        target_sources(kj-desktop PRIVATE $<TARGET_OBJECTS:kj_vst3_adapter> $<TARGET_OBJECTS:kj_plugin_common>)
        target_include_directories(kj-desktop PRIVATE "${PROJECT_SOURCE_DIR}/providers/vst3")
        target_compile_definitions(kj-desktop PRIVATE KJ_VST3_HOST=1 JUCE_PLUGINHOST_VST3=1)
        target_link_libraries(kj-desktop PRIVATE juce::juce_audio_processors juce::juce_cryptography)
        add_library(kj_clap_adapter OBJECT
            "${PROJECT_SOURCE_DIR}/providers/clap/clap_runtime.cpp"
            "${PROJECT_SOURCE_DIR}/providers/clap/clap_scanner.cpp"
            "${PROJECT_SOURCE_DIR}/providers/clap/clap_backend.cpp"
            "${PROJECT_SOURCE_DIR}/providers/clap/clap_editor.cpp"
            "${PROJECT_SOURCE_DIR}/providers/clap/clap_host.cpp")
        target_compile_features(kj_clap_adapter PRIVATE cxx_std_20)
        target_include_directories(kj_clap_adapter PRIVATE ${KJ_JUCE_INCLUDES})
        target_compile_definitions(kj_clap_adapter PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
            JUCE_ASIO=${KJ_JUCE_ASIO} JUCE_JACK=${KJ_JUCE_JACK} JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0 NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(kj_clap_adapter PRIVATE kj_device_contracts kj_clap_headers)
        target_sources(kj-desktop PRIVATE $<TARGET_OBJECTS:kj_clap_adapter>)
        target_include_directories(kj-desktop PRIVATE "${PROJECT_SOURCE_DIR}/providers/clap")
        target_compile_definitions(kj-desktop PRIVATE KJ_CLAP_HOST=1)
        target_link_libraries(kj-desktop PRIVATE kj_clap_headers)
        if(BUILD_TESTING)
            target_compile_definitions(kj_vst3_adapter PRIVATE KJ_EDITOR_REFERENCE_TEST=1)
            target_compile_definitions(kj_clap_adapter PRIVATE KJ_ENABLE_DESKTOP_VERIFICATION=1)
            juce_add_plugin(kj-vst3-abi-fixture COMPANY_NAME "KJ Tests"
                PLUGIN_MANUFACTURER_CODE KjTs PLUGIN_CODE AbI1 IS_SYNTH TRUE NEEDS_MIDI_INPUT TRUE
                FORMATS VST3 PRODUCT_NAME "KJ ABI Instrument" COPY_PLUGIN_AFTER_BUILD FALSE)
            target_compile_features(kj-vst3-abi-fixture PRIVATE cxx_std_20)
            target_compile_definitions(kj-vst3-abi-fixture PRIVATE JUCE_VST3_CAN_REPLACE_VST2=0
                JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)
            target_sources(kj-vst3-abi-fixture PRIVATE "${PROJECT_SOURCE_DIR}/tests/vst3/fixture.cpp")
            target_link_libraries(kj-vst3-abi-fixture PRIVATE juce::juce_audio_processors)
            target_sources(kj-desktop PRIVATE "${PROJECT_SOURCE_DIR}/tests/vst3/verification.cpp"
                "${PROJECT_SOURCE_DIR}/tests/vst3/switch_probe.cpp")
            add_test(NAME vst3-abi-workflow COMMAND kj-desktop --verify-vst3
                "${CMAKE_BINARY_DIR}/kj-vst3-abi-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Instrument.vst3"
                "${CMAKE_BINARY_DIR}/vst3-verification")
            set_tests_properties(vst3-abi-workflow PROPERTIES LABELS "desktop;integration;vst3" TIMEOUT 180)
            juce_add_plugin(kj-vst3-effect-fixture COMPANY_NAME "KJ Tests"
                PLUGIN_MANUFACTURER_CODE KjTs PLUGIN_CODE AbE1 IS_SYNTH FALSE NEEDS_MIDI_INPUT FALSE
                FORMATS VST3 PRODUCT_NAME "KJ ABI Effect" COPY_PLUGIN_AFTER_BUILD FALSE)
            target_compile_features(kj-vst3-effect-fixture PRIVATE cxx_std_20)
            target_compile_definitions(kj-vst3-effect-fixture PRIVATE JUCE_VST3_CAN_REPLACE_VST2=0
                JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)
            target_sources(kj-vst3-effect-fixture PRIVATE "${PROJECT_SOURCE_DIR}/tests/vst3/effect_fixture.cpp")
            target_link_libraries(kj-vst3-effect-fixture PRIVATE juce::juce_audio_processors)
            add_test(NAME vst3-effect-workflow COMMAND kj-desktop --verify-vst3-effect
                "${CMAKE_BINARY_DIR}/kj-vst3-effect-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Effect.vst3"
                "${CMAKE_BINARY_DIR}/vst3-verification")
            set_tests_properties(vst3-effect-workflow PROPERTIES LABELS "desktop;integration;vst3" TIMEOUT 65)
            add_test(NAME vst3-folders-workflow COMMAND kj-desktop --verify-vst3-folders
                "${CMAKE_BINARY_DIR}/kj-vst3-abi-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Instrument.vst3"
                "${CMAKE_BINARY_DIR}/kj-vst3-effect-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Effect.vst3"
                "${CMAKE_BINARY_DIR}/vst3-verification")
            set_tests_properties(vst3-folders-workflow PROPERTIES LABELS "desktop;integration;vst3" TIMEOUT 120)
            target_sources(kj-desktop PRIVATE "${PROJECT_SOURCE_DIR}/tests/vst3/isolation_probe.cpp")
            target_sources(kj-desktop PRIVATE "${PROJECT_SOURCE_DIR}/tests/vst3/editor_probe.cpp")
            add_test(NAME vst3-editor-isolation COMMAND kj-desktop --verify-isolation
                "${CMAKE_BINARY_DIR}/kj-vst3-abi-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Instrument.vst3"
                "${CMAKE_BINARY_DIR}/kj-vst3-effect-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Effect.vst3"
                "${CMAKE_BINARY_DIR}/editor-isolation.txt" --editors)
            set_tests_properties(vst3-editor-isolation PROPERTIES LABELS "desktop;integration;vst3" TIMEOUT 300)
            set(editor_case "${CMAKE_BINARY_DIR}/editor-workspace/$<CONFIG>")
            file(GENERATE OUTPUT "${editor_case}/bundle-path.txt" CONTENT
                "${CMAKE_BINARY_DIR}/kj-vst3-abi-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Instrument.vst3")
            file(GENERATE OUTPUT "${editor_case}/effect-path.txt" CONTENT
                "${CMAKE_BINARY_DIR}/kj-vst3-effect-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Effect.vst3")
            file(GENERATE OUTPUT "${editor_case}/editor-test" CONTENT "controlled fixtures")
            add_test(NAME vst3-editor-workspace COMMAND kj-desktop --verify-effect-live "${editor_case}")
            set_tests_properties(vst3-editor-workspace PROPERTIES LABELS "desktop;integration;vst3" TIMEOUT 420)
            add_test(NAME vst3-isolation-probe COMMAND kj-desktop --verify-isolation
                "${CMAKE_BINARY_DIR}/kj-vst3-abi-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Instrument.vst3"
                "${CMAKE_BINARY_DIR}/kj-vst3-effect-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Effect.vst3"
                "${CMAKE_BINARY_DIR}/isolation.tsv")
            set_tests_properties(vst3-isolation-probe PROPERTIES LABELS "desktop;integration;vst3" TIMEOUT 120)
            add_test(NAME vst3-isolation-faults COMMAND kj-desktop --verify-isolation
                "${CMAKE_BINARY_DIR}/kj-vst3-abi-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Instrument.vst3"
                "${CMAKE_BINARY_DIR}/kj-vst3-effect-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Effect.vst3"
                "${CMAKE_BINARY_DIR}/isolation-faults.txt" --faults)
            set_tests_properties(vst3-isolation-faults PROPERTIES LABELS "desktop;integration;vst3" TIMEOUT 300)
            add_test(NAME vst3-effect-determinism COMMAND kj-desktop --verify-effect-determinism
                "${CMAKE_BINARY_DIR}/kj-vst3-effect-fixture_artefacts/$<CONFIG>/VST3/KJ ABI Effect.vst3"
                "${CMAKE_BINARY_DIR}/vst3-verification")
            set_tests_properties(vst3-effect-determinism PROPERTIES LABELS "desktop;integration;vst3" TIMEOUT 120)
            set(clap_fixture_dir "${CMAKE_BINARY_DIR}/clap-fixtures/$<CONFIG>")
            foreach(fixture instrument effect)
                add_library(kj-clap-${fixture}-fixture SHARED "${PROJECT_SOURCE_DIR}/tests/clap/${fixture}.cpp")
                target_compile_features(kj-clap-${fixture}-fixture PRIVATE cxx_std_20)
                target_link_libraries(kj-clap-${fixture}-fixture PRIVATE kj_clap_headers)
                if(MSVC)
                    target_compile_options(kj-clap-${fixture}-fixture PRIVATE /utf-8)
                endif()
                set_target_properties(kj-clap-${fixture}-fixture PROPERTIES
                    PREFIX "" OUTPUT_NAME "kj-clap-${fixture}" SUFFIX ".clap"
                    RUNTIME_OUTPUT_DIRECTORY "${clap_fixture_dir}"
                    LIBRARY_OUTPUT_DIRECTORY "${clap_fixture_dir}"
                    ARCHIVE_OUTPUT_DIRECTORY "${clap_fixture_dir}"
                    PDB_OUTPUT_DIRECTORY "${clap_fixture_dir}")
            endforeach()
            target_sources(kj-desktop PRIVATE "${PROJECT_SOURCE_DIR}/tests/clap/verification.cpp"
                "${PROJECT_SOURCE_DIR}/tests/clap/workflow.cpp" "${PROJECT_SOURCE_DIR}/tests/clap/isolation.cpp"
                "${PROJECT_SOURCE_DIR}/tests/clap/editor.cpp")
            add_test(NAME clap-scan-workflow COMMAND kj-desktop --verify-clap-scan
                "${clap_fixture_dir}/kj-clap-instrument.clap"
                "${clap_fixture_dir}/kj-clap-effect.clap"
                "${CMAKE_BINARY_DIR}/clap-verification")
            set_tests_properties(clap-scan-workflow PROPERTIES LABELS "desktop;integration;clap" TIMEOUT 180)
            add_test(NAME clap-workflow COMMAND kj-desktop --verify-clap-workflow
                "${clap_fixture_dir}/kj-clap-instrument.clap"
                "${clap_fixture_dir}/kj-clap-effect.clap"
                "${CMAKE_BINARY_DIR}/clap-workflow-verification")
            set_tests_properties(clap-workflow PROPERTIES LABELS "desktop;integration;clap" TIMEOUT 240)
            add_test(NAME clap-isolation COMMAND kj-desktop --verify-clap-isolation
                "${clap_fixture_dir}/kj-clap-instrument.clap"
                "${clap_fixture_dir}/kj-clap-effect.clap"
                "${CMAKE_BINARY_DIR}/clap-isolation-verification")
            set_tests_properties(clap-isolation PROPERTIES LABELS "desktop;integration;clap" TIMEOUT 120)
            add_test(NAME clap-editor COMMAND kj-desktop --verify-clap-editor
                "${clap_fixture_dir}/kj-clap-instrument.clap"
                "${clap_fixture_dir}/kj-clap-effect.clap"
                "${CMAKE_BINARY_DIR}/clap-editor-verification")
            set_tests_properties(clap-editor PROPERTIES LABELS "desktop;integration;clap" TIMEOUT 180)
        endif()
    endif()
    target_link_libraries(kj-desktop PRIVATE kj_platform)
    set_source_files_properties("${PROJECT_SOURCE_DIR}/modules/ui/core/LiveSession.cpp"
        PROPERTIES COMPILE_OPTIONS "/W4;/utf-8")
endif()
# The notices of code compiled into KJ travel with it.
add_custom_command(TARGET kj-desktop POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${PROJECT_SOURCE_DIR}/third_party/signalsmith-stretch/licenses"
            "$<TARGET_FILE_DIR:kj-desktop>/licenses/signalsmith"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:kj-desktop>/licenses/xiph"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_OGG_SOURCE}/COPYING"
            "$<TARGET_FILE_DIR:kj-desktop>/licenses/xiph/ogg-COPYING.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_VORBIS_SOURCE}/COPYING"
            "$<TARGET_FILE_DIR:kj-desktop>/licenses/xiph/vorbis-COPYING.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_FLAC_SOURCE}/COPYING.Xiph"
            "$<TARGET_FILE_DIR:kj-desktop>/licenses/xiph/flac-COPYING.Xiph.txt"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:kj-desktop>/licenses/zstd"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_ZSTD_SOURCE}/LICENSE"
            "$<TARGET_FILE_DIR:kj-desktop>/licenses/zstd/LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:kj-desktop>/licenses/lame"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_LAME_SOURCE}/COPYING"
            "$<TARGET_FILE_DIR:kj-desktop>/licenses/lame/COPYING.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_LAME_SOURCE}/LICENSE"
            "$<TARGET_FILE_DIR:kj-desktop>/licenses/lame/LICENSE.txt" VERBATIM)
if(KJ_CLAP_SOURCE)
    add_custom_command(TARGET kj-desktop POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:kj-desktop>/licenses/clap"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${KJ_CLAP_SOURCE}/LICENSE"
                "$<TARGET_FILE_DIR:kj-desktop>/licenses/clap/LICENSE.txt" VERBATIM)
endif()
if(BUILD_TESTING)
    target_compile_definitions(kj-desktop PRIVATE KJ_ENABLE_DESKTOP_VERIFICATION=1)
    set(verification_source "${PROJECT_SOURCE_DIR}/tests/desktop/WorkspaceVerification.cpp")
    set(compensation_source "${PROJECT_SOURCE_DIR}/tests/desktop/CompensationVerification.cpp")
    set(continuity_source "${PROJECT_SOURCE_DIR}/tests/desktop/ContinuityVerification.cpp")
    set(instrument_source "${PROJECT_SOURCE_DIR}/tests/desktop/InstrumentVerification.cpp")
    set(effect_source "${PROJECT_SOURCE_DIR}/tests/desktop/EffectVerification.cpp")
    set(opening_source "${PROJECT_SOURCE_DIR}/tests/desktop/OpeningVerification.cpp")
    set(live_tools_source "${PROJECT_SOURCE_DIR}/tests/desktop/LiveToolsVerification.cpp")
    set(recording_source "${PROJECT_SOURCE_DIR}/tests/desktop/RecordingVerification.cpp")
    set(multicore_source "${PROJECT_SOURCE_DIR}/tests/desktop/MulticoreVerification.cpp")
    target_sources(kj-desktop PRIVATE "${verification_source}" "${compensation_source}" "${continuity_source}" "${instrument_source}" "${effect_source}" "${opening_source}" "${live_tools_source}" "${recording_source}")
    target_sources(kj-desktop PRIVATE "${multicore_source}")
    # Verification reads the fixtures from the source tree. No project ships beside the executable.
    set_source_files_properties("${verification_source}" "${opening_source}" PROPERTIES
        COMPILE_DEFINITIONS "KJ_TEST_FIXTURES=\"${PROJECT_SOURCE_DIR}/tests/fixtures\"")
    if(MSVC)
        set_source_files_properties("${verification_source}" "${compensation_source}" "${continuity_source}" "${instrument_source}" "${effect_source}" "${opening_source}" "${live_tools_source}" "${recording_source}" "${multicore_source}" PROPERTIES COMPILE_OPTIONS "/W4;/utf-8")
    endif()
    add_test(NAME compensation-transport-workflow COMMAND kj-desktop --verify-compensation)
    set_tests_properties(compensation-transport-workflow PROPERTIES LABELS "desktop;audio;compensation" TIMEOUT 30)
    add_test(NAME recording-desktop-workflow COMMAND kj-desktop --verify-recording "${CMAKE_BINARY_DIR}/recording-verification")
    set_tests_properties(recording-desktop-workflow PROPERTIES LABELS "desktop;audio;integration" TIMEOUT 120)
    add_test(NAME live-tools-shipped COMMAND kj-desktop --verify-live-tools
        "${PROJECT_SOURCE_DIR}/services/mcp-worker/internal/tools/shipped.json")
    set_tests_properties(live-tools-shipped PROPERTIES LABELS "desktop;mcp" TIMEOUT 20)
    add_test(NAME continuity-transport-workflow COMMAND kj-desktop --verify-continuity)
    set_tests_properties(continuity-transport-workflow PROPERTIES LABELS "desktop;audio" TIMEOUT 120)
    add_test(NAME instrument-desktop-workflow
        COMMAND kj-desktop --verify-instrument-ui "${CMAKE_BINARY_DIR}/instrument-verification")
    set_tests_properties(instrument-desktop-workflow PROPERTIES LABELS "desktop;integration" TIMEOUT 45)
    add_test(NAME effect-desktop-workflow
        COMMAND kj-desktop --verify-effect-ui "${CMAKE_BINARY_DIR}/effect-verification")
    set_tests_properties(effect-desktop-workflow PROPERTIES LABELS "desktop;integration" TIMEOUT 45)
    add_test(NAME desktop-workflow
        COMMAND kj-desktop --verify-ui "${CMAKE_BINARY_DIR}/desktop-verification")
    set_tests_properties(desktop-workflow PROPERTIES LABELS "desktop;integration" TIMEOUT 120)
    add_test(NAME production-desktop-workflow
        COMMAND kj-desktop --verify-production-ui "${CMAKE_BINARY_DIR}/production-verification")
    set_tests_properties(production-desktop-workflow PROPERTIES LABELS "desktop;integration" TIMEOUT 30)
    add_test(NAME opening-desktop-workflow
        COMMAND kj-desktop --verify-opening "${CMAKE_BINARY_DIR}/opening-verification")
    set_tests_properties(opening-desktop-workflow PROPERTIES LABELS "desktop;integration" TIMEOUT 45)
    add_test(NAME asset-desktop-workflow
        COMMAND kj-desktop --verify-assets-ui "${CMAKE_BINARY_DIR}/asset-desktop-verification")
    set_tests_properties(asset-desktop-workflow PROPERTIES LABELS "desktop;integration;assets" TIMEOUT 45)
    add_test(NAME sample-analysis-desktop-workflow
        COMMAND kj-desktop --verify-sample-ui "${CMAKE_BINARY_DIR}/sample-analysis-verification")
    set_tests_properties(sample-analysis-desktop-workflow PROPERTIES LABELS "desktop;integration;assets" TIMEOUT 45)
    add_test(NAME channel-rack-desktop-workflow
        COMMAND kj-desktop --verify-rack-ui "${CMAKE_BINARY_DIR}/channel-rack-verification")
    set_tests_properties(channel-rack-desktop-workflow PROPERTIES LABELS "desktop;integration;patterns" TIMEOUT 45)
    add_test(NAME multicore-desktop-workflow
        COMMAND kj-desktop --verify-multicore "${CMAKE_BINARY_DIR}/multicore-verification")
    set_tests_properties(multicore-desktop-workflow PROPERTIES LABELS "desktop;audio;integration" TIMEOUT 120)
    if(WIN32)
        target_compile_definitions(kj-desktop PRIVATE KJ_ENABLE_LIVE_VERIFICATION=1)
        juce_add_gui_app(kj-provider-test-desktop PRODUCT_NAME "KJ Provider Verification" COMPANY_NAME "KJ")
        target_compile_features(kj-provider-test-desktop PRIVATE cxx_std_20)
        set_source_files_properties("${PROJECT_SOURCE_DIR}/tests/providers/desktop.cpp"
            PROPERTIES COMPILE_OPTIONS "/W4;/utf-8")
        add_dependencies(kj-provider-test-desktop kj-desktop-identity)
        target_include_directories(kj-provider-test-desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
        target_compile_definitions(kj-provider-test-desktop PRIVATE KJ_ENABLE_DESKTOP_VERIFICATION=1
            KJ_BUILD_CONFIGURATION="$<CONFIG>")
        target_sources(kj-provider-test-desktop PRIVATE
            "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementPatterns.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementTiming.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementVariants.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/VariantTray.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementSections.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementAutomation.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/core/FloatingWindow.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/patterns/ChannelRack.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/workspace/Opening.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/workspace/Workspace.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/workspace/WorkspaceCompare.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/workspace/WorkspaceRecording.cpp"
            "${PROJECT_SOURCE_DIR}/tests/providers/desktop.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/core/LiveSession.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/core/WindowsNotifier.cpp")
        target_include_directories(kj-provider-test-desktop PRIVATE "${PROJECT_SOURCE_DIR}/modules/ui")
        target_compile_definitions(kj-provider-test-desktop PRIVATE JUCE_ASIO=${KJ_JUCE_ASIO} JUCE_JACK=${KJ_JUCE_JACK} JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0 JUCE_USE_MP3AUDIOFORMAT=1)
        target_link_libraries(kj-provider-test-desktop PRIVATE kj_api kj_platform kj_persistence kj_media kj_audio
            kj_application_devices kj_media_services kj_scripting kj_test_provider juce::juce_gui_basics juce::juce_audio_devices juce::juce_audio_formats)
        add_test(NAME device-provider-editor COMMAND kj-provider-test-desktop
            --verify-ui "${CMAKE_BINARY_DIR}/provider-editor-verification")
        set_tests_properties(device-provider-editor PROPERTIES LABELS "desktop;architecture" TIMEOUT 20)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME processor-owner-shutdown COMMAND "${Python3_EXECUTABLE}"
                "${PROJECT_SOURCE_DIR}/tests/providers/watchdog.py" "$<TARGET_FILE:kj-provider-test-desktop>"
                "${CMAKE_BINARY_DIR}/owner-verification")
            set_tests_properties(processor-owner-shutdown PROPERTIES LABELS "desktop;architecture" TIMEOUT 75)
        endif()
        add_test(NAME timeline-desktop-workflow
            COMMAND kj-desktop --verify-timeline-ui "${CMAKE_BINARY_DIR}/timeline-verification")
        set_tests_properties(timeline-desktop-workflow PROPERTIES LABELS "desktop;integration" TIMEOUT 30)
        add_test(NAME held-keys-desktop-workflow
            COMMAND kj-desktop --verify-held-keys "${CMAKE_BINARY_DIR}/held-keys-verification")
        set_tests_properties(held-keys-desktop-workflow PROPERTIES LABELS "desktop;integration" TIMEOUT 30 SKIP_RETURN_CODE 2 RUN_SERIAL TRUE)
        find_program(KJ_PWSH pwsh)
        if(KJ_PWSH)
            add_test(NAME live-desktop-workflow
                COMMAND "${KJ_PWSH}" -NoProfile -File "${PROJECT_SOURCE_DIR}/tools/test-live-session.ps1"
                    -Executable "$<TARGET_FILE:kj-desktop>" -Headless "$<TARGET_FILE:kj-headless>"
                    -ReportDirectory "${CMAKE_BINARY_DIR}/live-verification")
            set_tests_properties(live-desktop-workflow PROPERTIES LABELS "desktop;integration;live" TIMEOUT 75)
        endif()
    endif()
endif()
