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

find_package(Git QUIET)
set(identity "${CMAKE_CURRENT_BINARY_DIR}/generated/kj_build_identity.hpp")
add_custom_target(kj-desktop-identity
    COMMAND "${CMAKE_COMMAND}" "-DGIT=${GIT_EXECUTABLE}" "-DSOURCE=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT=${identity}" -P "${PROJECT_SOURCE_DIR}/cmake/DesktopBuildIdentity.cmake"
    BYPRODUCTS "${identity}"
    VERBATIM
)
juce_add_gui_app(kj-desktop PRODUCT_NAME "KJ" COMPANY_NAME "KJ")
add_dependencies(kj-desktop kj-desktop-identity)
target_include_directories(kj-desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(kj-desktop PRIVATE KJ_BUILD_CONFIGURATION="$<CONFIG>" KJ_VERSION="${KJ_PRODUCT_VERSION}")
target_compile_features(kj-desktop PRIVATE cxx_std_20)
target_compile_definitions(kj-desktop PRIVATE JUCE_ASIO=0 JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)
target_include_directories(kj-desktop PRIVATE "${PROJECT_SOURCE_DIR}/modules/ui")
set(KJ_DESKTOP_SOURCES
    "${PROJECT_SOURCE_DIR}/apps/desktop/main.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementPatterns.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/arrangement/ArrangementTiming.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/patterns/ChannelRack.cpp"
    "${PROJECT_SOURCE_DIR}/modules/ui/workspace/Workspace.cpp"
)
target_sources(kj-desktop PRIVATE ${KJ_DESKTOP_SOURCES})
if(MSVC)
    set_source_files_properties(${KJ_DESKTOP_SOURCES} PROPERTIES COMPILE_OPTIONS "/W4;/utf-8")
endif()
target_link_libraries(kj-desktop PRIVATE kj_api kj_persistence kj_media kj_audio kj_application_devices
    juce::juce_gui_basics juce::juce_audio_devices
)
if(WIN32)
    target_sources(kj-desktop PRIVATE "${PROJECT_SOURCE_DIR}/modules/ui/core/LiveSession.cpp")
    target_link_libraries(kj-desktop PRIVATE kj_platform)
    set_source_files_properties("${PROJECT_SOURCE_DIR}/modules/ui/core/LiveSession.cpp"
        PROPERTIES COMPILE_OPTIONS "/W4;/utf-8")
endif()
add_custom_command(TARGET kj-desktop POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${PROJECT_SOURCE_DIR}/tests/fixtures/evening-desktop.kj"
            "${PROJECT_SOURCE_DIR}/tests/fixtures/harbor-signals.kj"
            "${PROJECT_SOURCE_DIR}/tests/fixtures/lantern-crossing.kj"
            "${PROJECT_SOURCE_DIR}/tests/fixtures/copper-coast.kj"
            "${PROJECT_SOURCE_DIR}/tests/fixtures/after-hours/after-hours.kj"
            "${PROJECT_SOURCE_DIR}/tests/fixtures/yard-signal/yard-signal.kj"
            "$<TARGET_FILE_DIR:kj-desktop>"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${PROJECT_SOURCE_DIR}/tests/fixtures/after-hours/after-hours.kj.kj-assets"
            "$<TARGET_FILE_DIR:kj-desktop>/after-hours.kj.kj-assets"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${PROJECT_SOURCE_DIR}/tests/fixtures/yard-signal/yard-signal.kj.kj-assets"
            "$<TARGET_FILE_DIR:kj-desktop>/yard-signal.kj.kj-assets"
)
if(BUILD_TESTING)
    target_compile_definitions(kj-desktop PRIVATE KJ_ENABLE_DESKTOP_VERIFICATION=1)
    set(verification_source "${PROJECT_SOURCE_DIR}/tests/desktop/WorkspaceVerification.cpp")
    target_sources(kj-desktop PRIVATE "${verification_source}")
    if(MSVC)
        set_source_files_properties("${verification_source}" PROPERTIES COMPILE_OPTIONS "/W4;/utf-8")
    endif()
    add_test(NAME desktop-workflow
        COMMAND kj-desktop --verify-ui "${CMAKE_BINARY_DIR}/desktop-verification")
    set_tests_properties(desktop-workflow PROPERTIES LABELS "desktop;integration" TIMEOUT 30)
    add_test(NAME production-desktop-workflow
        COMMAND kj-desktop --verify-production-ui "${CMAKE_BINARY_DIR}/production-verification")
    set_tests_properties(production-desktop-workflow PROPERTIES LABELS "desktop;integration" TIMEOUT 30)
    add_test(NAME asset-desktop-workflow
        COMMAND kj-desktop --verify-assets-ui "${CMAKE_BINARY_DIR}/asset-desktop-verification")
    set_tests_properties(asset-desktop-workflow PROPERTIES LABELS "desktop;integration;assets" TIMEOUT 45)
    add_test(NAME channel-rack-desktop-workflow
        COMMAND kj-desktop --verify-rack-ui "${CMAKE_BINARY_DIR}/channel-rack-verification")
    set_tests_properties(channel-rack-desktop-workflow PROPERTIES LABELS "desktop;integration;patterns" TIMEOUT 45)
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
            "${PROJECT_SOURCE_DIR}/modules/ui/patterns/ChannelRack.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/workspace/Workspace.cpp"
            "${PROJECT_SOURCE_DIR}/tests/providers/desktop.cpp"
            "${PROJECT_SOURCE_DIR}/modules/ui/core/LiveSession.cpp")
        target_include_directories(kj-provider-test-desktop PRIVATE "${PROJECT_SOURCE_DIR}/modules/ui")
        target_compile_definitions(kj-provider-test-desktop PRIVATE JUCE_ASIO=0 JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)
        target_link_libraries(kj-provider-test-desktop PRIVATE kj_api kj_platform kj_persistence kj_media kj_audio
            kj_application_devices kj_test_provider juce::juce_gui_basics juce::juce_audio_devices)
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
        configure_file("${PROJECT_SOURCE_DIR}/tests/fixtures/live-session.kj"
                       "${CMAKE_BINARY_DIR}/live-session.kj" COPYONLY)
        add_custom_command(TARGET kj-desktop POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_BINARY_DIR}/live-session.kj"
                "$<TARGET_FILE_DIR:kj-desktop>/live-session.kj")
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
