cmake_minimum_required(VERSION 3.24)

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef run_id)
set(WORK "${WORK}/headless-loop-${run_id}")
file(MAKE_DIRECTORY "${WORK}")

function(run output)
    execute_process(COMMAND "${KJ}" ${ARGN} RESULT_VARIABLE status
        OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr ENCODING UTF-8)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "${ARGN} failed (${status}): ${stderr}")
    endif()
    set(${output} "${stdout}" PARENT_SCOPE)
endfunction()

function(refuse pattern)
    execute_process(COMMAND "${KJ}" ${ARGN} RESULT_VARIABLE status
        OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr ENCODING UTF-8)
    if(status EQUAL 0 OR NOT stderr MATCHES "${pattern}")
        message(FATAL_ERROR "${ARGN} must fail with ${pattern}: status ${status}, stderr ${stderr}")
    endif()
endfunction()

file(MAKE_DIRECTORY "${WORK}/work" "${WORK}/out")
run(unused new "${WORK}/work/empty.kj" "Loop test")
run(unused script "${WORK}/work/empty.kj" "${LOOP_LUA}" "${WORK}/work/loop.kj")

run(loop_json render "${WORK}/work/loop.kj" "${WORK}/out/loop.wav" --stereo --loop --section Loop --tail cut
    --report --loudness --overwrite)
string(JSON loop GET "${loop_json}" loop)
string(JSON loop_frames GET "${loop_json}" loopFrames)
string(JSON frames GET "${loop_json}" frames)
string(JSON pass_diff GET "${loop_json}" loopPassDifference)
string(JSON warnings_length LENGTH "${loop_json}" loopWarnings)
string(JSON clipped GET "${loop_json}" clippedSamples)
if(NOT loop OR NOT loop_frames EQUAL 480000 OR NOT frames EQUAL 480000 OR NOT pass_diff EQUAL 0
   OR NOT warnings_length EQUAL 0 OR NOT clipped EQUAL 0)
    message(FATAL_ERROR "Unexpected loop report: ${loop_json}")
endif()

file(READ "${WORK}/out/loop.wav" loop_hex HEX)
string(FIND "${loop_hex}" "736d706c3c000000" smpl_at)
if(smpl_at EQUAL -1)
    message(FATAL_ERROR "Loop WAV has no smpl chunk")
endif()
math(EXPR end_at "${smpl_at} + 2 * (8 + 48)")
math(EXPR count_at "${smpl_at} + 2 * (8 + 28)")
math(EXPR length_at "${smpl_at} + 8")
string(SUBSTRING "${loop_hex}" ${length_at} 8 smpl_length)
string(SUBSTRING "${loop_hex}" ${count_at} 8 smpl_count)
string(SUBSTRING "${loop_hex}" ${end_at} 8 smpl_end)
if(NOT smpl_length STREQUAL "3c000000" OR NOT smpl_count STREQUAL "01000000" OR NOT smpl_end STREQUAL "ff520700")
    message(FATAL_ERROR "Unexpected smpl fields: length ${smpl_length}, count ${smpl_count}, end ${smpl_end}")
endif()

run(mono_json render "${WORK}/work/loop.kj" "${WORK}/out/loop-mono.wav" --mono --loop --section Loop
    --lufs -20 --report --overwrite)
string(JSON mono_channels GET "${mono_json}" channels)
string(JSON mono_loop_frames GET "${mono_json}" loopFrames)
string(JSON mono_integrated GET "${mono_json}" integratedLufs)
if(NOT mono_channels EQUAL 1 OR NOT mono_loop_frames EQUAL 480000 OR NOT mono_integrated MATCHES "^-20([.]0[0-9]?)?$")
    message(FATAL_ERROR "Unexpected mono loop report: ${mono_json}")
endif()

refuse("invalid:" render "${WORK}/work/loop.kj" "${WORK}/out/no-range.wav" --stereo --loop)
refuse("invalid:" render "${WORK}/work/loop.kj" "${WORK}/out/no-prod.wav" --loop --range 0 3840)
refuse("invalid:" render "${WORK}/work/loop.kj" "${WORK}/out/flac.flac" --stereo --loop --range 0 3840 --file-format flac)
refuse("invalid:" render "${WORK}/work/loop.kj" "${WORK}/out/trim.wav" --stereo --loop --range 0 3840 --tail trim)
refuse("invalid:" render "${WORK}/work/loop.kj" "${WORK}/out/tracks" --stereo --loop --range 0 3840 --tracks all)
refuse("invalid:" render "${WORK}/work/loop.kj" "${WORK}/out/versions" --stereo --loop --range 0 3840 --versions suggested)
if(EXISTS "${WORK}/out/no-range.wav" OR EXISTS "${WORK}/out/no-prod.wav" OR EXISTS "${WORK}/out/flac.flac"
   OR EXISTS "${WORK}/out/trim.wav" OR EXISTS "${WORK}/out/tracks" OR EXISTS "${WORK}/out/versions")
    message(FATAL_ERROR "A refused loop request left an output behind")
endif()
