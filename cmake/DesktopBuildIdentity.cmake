set(commit "unknown")
set(state "unknown")
if(DEFINED GIT AND EXISTS "${GIT}")
    execute_process(COMMAND "${GIT}" -C "${SOURCE}" rev-parse --verify HEAD
        RESULT_VARIABLE revision_result OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    execute_process(COMMAND "${GIT}" -C "${SOURCE}" status --porcelain=v1 --untracked-files=normal
        RESULT_VARIABLE status_result OUTPUT_VARIABLE status OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(revision_result EQUAL 0 AND revision MATCHES "^[0-9a-f]+$")
        set(commit "${revision}")
    endif()
    if(status_result EQUAL 0)
        if(status STREQUAL "")
            set(state "clean")
        else()
            set(state "dirty")
        endif()
    endif()
endif()
file(CONFIGURE OUTPUT "${OUTPUT}" CONTENT [=[
#pragma once
#define KJ_BUILD_COMMIT "@commit@"
#define KJ_BUILD_STATE "@state@"
]=] @ONLY NEWLINE_STYLE LF)
