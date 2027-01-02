cmake_minimum_required(VERSION 3.24)

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef run_id)
set(WORK "${WORK}/headless-delivery-${run_id}")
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

set(source "${FIXTURES}/evening-study.kj")

# Old stereo requests stay byte-identical to the stage 1 package.
run(unused render "${source}" "${WORK}/old.wav" --stereo --range 0 3840 --format pcm24 --dither
    --tail trim --silence-db -72 --overwrite --report --loudness)
file(SHA256 "${WORK}/old.wav" old_sha)
if(NOT old_sha STREQUAL "624bfc82495f323a69b3af7989a4eb438ad0ce5ac869560977f3f2699d511d4d")
    message(FATAL_ERROR "The old stereo export changed bytes: ${old_sha}")
endif()

# Mono stereo fold and odd 24-bit WAV padding.
run(mono_json render "${source}" "${WORK}/mono.wav" --mono --range 0 3840 --format pcm24 --tail cut
    --overwrite --report)
string(JSON renderer GET "${mono_json}" renderer)
string(JSON channels GET "${mono_json}" channels)
string(JSON format GET "${mono_json}" format)
string(JSON mono GET "${mono_json}" mono)
string(JSON frames GET "${mono_json}" frames)
if(NOT renderer STREQUAL "native-mono" OR NOT channels EQUAL 1 OR NOT format STREQUAL "pcm24" OR NOT mono)
    message(FATAL_ERROR "Unexpected mono report: ${mono_json}")
endif()
math(EXPR expected_bytes "${frames} * 3 + 44")
file(SIZE "${WORK}/mono.wav" actual_bytes)
if(NOT actual_bytes EQUAL expected_bytes)
    message(FATAL_ERROR "Mono WAV size ${actual_bytes} != ${expected_bytes}")
endif()

run(odd_json render "${source}" "${WORK}/odd.wav" --mono --range 0 1 --format pcm24 --tail cut --overwrite --report)
string(JSON odd_frames GET "${odd_json}" frames)
math(EXPR odd_remainder "${odd_frames} % 2")
math(EXPR expected_odd_bytes "${odd_frames} * 3 + 44 + 1")
math(EXPR expected_odd_hex "${expected_odd_bytes} * 2")
file(READ "${WORK}/odd.wav" odd_hex HEX)
string(LENGTH "${odd_hex}" odd_length)
string(SUBSTRING "${odd_hex}" 44 4 odd_channels)
math(EXPR odd_tail_at "${odd_length} - 2")
string(SUBSTRING "${odd_hex}" ${odd_tail_at} 2 odd_tail)
if(NOT odd_remainder EQUAL 1 OR NOT odd_length EQUAL expected_odd_hex OR NOT odd_channels STREQUAL "0100"
   OR NOT odd_tail STREQUAL "00")
    message(FATAL_ERROR "Odd mono 24-bit WAV layout is wrong: frames ${odd_frames}, length ${odd_length}, channels ${odd_channels}, tail ${odd_tail}")
endif()

# Loudness target, peak target, capped target and a ceiling alone.
run(lufs_json render "${source}" "${WORK}/lufs.wav" --stereo --range 0 3840 --format float32
    --lufs -18 --overwrite --report)
string(JSON lufs_integrated GET "${lufs_json}" integratedLufs)
string(JSON lufs_target GET "${lufs_json}" targetLufs)
string(JSON lufs_ceiling GET "${lufs_json}" truePeakCeilingDbtp)
string(JSON lufs_capped GET "${lufs_json}" targetCapped)
if(NOT lufs_target EQUAL -18 OR NOT lufs_ceiling EQUAL -1 OR lufs_capped
   OR NOT lufs_integrated MATCHES "^-18([.]0[0-9]?)?$")
    message(FATAL_ERROR "Unexpected loudness target report: ${lufs_json}")
endif()

run(peak_json render "${source}" "${WORK}/peak.wav" --stereo --range 0 3840 --format pcm24
    --peak -6 --overwrite --report)
string(JSON peak_peak GET "${peak_json}" peakDbfs)
string(JSON peak_target GET "${peak_json}" targetPeakDbfs)
string(JSON peak_capped GET "${peak_json}" targetCapped)
if(NOT peak_target EQUAL -6 OR peak_capped OR NOT peak_peak MATCHES "^-6([.]0[0-9]?)?$")
    message(FATAL_ERROR "Unexpected peak target report: ${peak_json}")
endif()

run(cap_json render "${source}" "${WORK}/cap.wav" --stereo --range 0 3840 --format float32
    --lufs 0 --true-peak -1 --overwrite --report)
string(JSON cap_capped GET "${cap_json}" targetCapped)
string(JSON cap_true GET "${cap_json}" truePeakDbtp)
string(JSON cap_clipped GET "${cap_json}" clippedSamples)
if(NOT cap_capped OR NOT cap_clipped EQUAL 0 OR NOT cap_true MATCHES "^-1([.]0[0-9]?)?$")
    message(FATAL_ERROR "Unexpected capped target report: ${cap_json}")
endif()

run(ceiling_json render "${source}" "${WORK}/ceiling.wav" --stereo --range 0 3840 --format pcm24
    --true-peak -20 --overwrite --report)
string(JSON ceiling_value GET "${ceiling_json}" truePeakCeilingDbtp)
string(JSON ceiling_state GET "${ceiling_json}" targetCapped)
string(JSON ceiling_true GET "${ceiling_json}" truePeakDbtp)
string(JSON ceiling_gain GET "${ceiling_json}" gainDb)
if(NOT ceiling_value EQUAL -20 OR ceiling_state OR NOT ceiling_true MATCHES "^-20([.]0[0-9]?)?$"
   OR NOT ceiling_gain MATCHES "^-")
    message(FATAL_ERROR "Unexpected ceiling-only report: ${ceiling_json}")
endif()

run(mono_target_json render "${source}" "${WORK}/mono-target.wav" --mono --range 0 3840 --format pcm24
    --lufs -18 --overwrite --report)
string(JSON mt_renderer GET "${mono_target_json}" renderer)
string(JSON mt_channels GET "${mono_target_json}" channels)
string(JSON mt_integrated GET "${mono_target_json}" integratedLufs)
if(NOT mt_renderer STREQUAL "native-mono" OR NOT mt_channels EQUAL 1 OR NOT mt_integrated MATCHES "^-18([.]0[0-9]?)?$")
    message(FATAL_ERROR "Unexpected mono target report: ${mono_target_json}")
endif()

# Invalid combinations write nothing and keep existing outputs.
file(SHA256 "${WORK}/mono.wav" mono_before)
refuse("invalid:" render "${source}" "${WORK}/mono.wav" --mono --range 0 3840 --lufs -71 --overwrite)
file(SHA256 "${WORK}/mono.wav" mono_after)
if(NOT mono_after STREQUAL mono_before)
    message(FATAL_ERROR "A refused target changed the existing file")
endif()
refuse("invalid:" render "${source}" "${WORK}/bad.wav" --stereo --range 0 3840 --lufs -18 --peak -6)
refuse("invalid:" render "${source}" "${WORK}/bad.wav" --stereo --range 0 3840 --true-peak 1)
refuse("invalid:" render "${source}" "${WORK}/tracks-mono" --mono --tracks all --range 0 3840)
refuse("invalid:" render "${source}" "${WORK}/versions-loud" --stereo --versions suggested --lufs -18 --range 0 3840)
if(EXISTS "${WORK}/bad.wav" OR EXISTS "${WORK}/tracks-mono" OR EXISTS "${WORK}/versions-loud")
    message(FATAL_ERROR "A refused delivery request left an output behind")
endif()

# Reference mono remains the historical path without a production switch.
run(reference_json render "${source}" "${WORK}/reference.wav" --range 0 3840 --overwrite --report)
string(JSON reference_renderer GET "${reference_json}" renderer)
string(JSON reference_channels GET "${reference_json}" channels)
if(NOT reference_renderer STREQUAL "reference-sine" OR NOT reference_channels EQUAL 1)
    message(FATAL_ERROR "Reference mono export changed: ${reference_json}")
endif()
