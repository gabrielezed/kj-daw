cmake_minimum_required(VERSION 3.24)

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef run_id)
set(WORK "${WORK}/headless-batch-${run_id}")
file(MAKE_DIRECTORY "${WORK}/work")
file(TO_CMAKE_PATH "${WORK}" WORK_PATH)

file(WRITE "${WORK}/work/tone.lua" [=[local track = kj.tracks.add{ name = "Tone" }
kj.devices.assign_instrument{ track = track, type = "kj.wave-synth" }
kj.devices.set_parameter{ track = track, parameter = "osc1-free", value = false }
kj.devices.set_parameter{ track = track, parameter = "mod1-amount", value = 0 }
local pitch = 60
if kj.args and kj.args.pitch then pitch = kj.args.pitch end
local bar = 1920
local clip = kj.clips.add{ track = track, name = "Tone", start = 0, length = bar }
kj.midi.add_notes{ clip = clip, notes = { { 0, bar, pitch, 100 } } }
kj.markers.add{ name = "Loop", start = 0, length = bar }
return { pitch = pitch, seed = kj.seed }
]=])
file(WRITE "${WORK}/work/fail.lua" "error(\"boom\")\n")

function(run_batch output status_var)
    execute_process(COMMAND "${KJ}" batch ${ARGN}
        WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE status
        OUTPUT_VARIABLE captured_out ERROR_VARIABLE captured_err ENCODING UTF-8)
    set(${output} "${captured_out}" PARENT_SCOPE)
    set(${output}_stderr "${captured_err}" PARENT_SCOPE)
    set(${status_var} "${status}" PARENT_SCOPE)
endfunction()

set(valid_json "${WORK}/work/valid.json")
file(WRITE "${valid_json}" "{
  \"version\": 1,
  \"output\": \"${WORK_PATH}/out-valid\",
  \"assets\": [
    {\"name\": \"a\", \"script\": \"${WORK_PATH}/work/tone.lua\", \"args\": {\"pitch\": 60}, \"seed\": 11, \"fileName\": \"a.wav\", \"tail\": \"trim\", \"loudness\": -18},
    {\"name\": \"b\", \"script\": \"${WORK_PATH}/work/tone.lua\", \"args\": {\"pitch\": 67}, \"seed\": 12, \"fileName\": \"b.ogg\", \"fileFormat\": \"ogg\", \"quality\": 5, \"mono\": true, \"tail\": \"trim\", \"loudness\": -20},
    {\"name\": \"c\", \"script\": \"${WORK_PATH}/work/tone.lua\", \"seed\": 13, \"fileName\": \"loop.wav\", \"loop\": true, \"section\": \"Loop\", \"tail\": \"cut\", \"mono\": true, \"loudness\": -20}
  ]
}\n")

run_batch(valid_out valid_status "${valid_json}" --jobs 1)
if(NOT valid_status EQUAL 0)
    message(FATAL_ERROR "valid batch failed (${valid_status}): ${valid_out_stderr}")
endif()
string(JSON status GET "${valid_out}" status)
string(JSON counts_total GET "${valid_out}" counts total)
string(JSON counts_ok GET "${valid_out}" counts ok)
string(JSON counts_failed GET "${valid_out}" counts failed)
string(JSON assets_length LENGTH "${valid_out}" assets)
if(NOT status STREQUAL "ok" OR NOT counts_total EQUAL 3 OR NOT counts_ok EQUAL 3 OR NOT counts_failed EQUAL 0 OR NOT assets_length EQUAL 3)
    message(FATAL_ERROR "Unexpected valid manifest: ${valid_out}")
endif()
foreach(index 0 1 2)
    string(JSON asset_status GET "${valid_out}" assets ${index} status)
    if(NOT asset_status STREQUAL "ok")
        message(FATAL_ERROR "Unexpected asset at ${index}: ${valid_out}")
    endif()
endforeach()
string(JSON name0 GET "${valid_out}" assets 0 name)
string(JSON name1 GET "${valid_out}" assets 1 name)
string(JSON name2 GET "${valid_out}" assets 2 name)
if(NOT name0 STREQUAL "a" OR NOT name1 STREQUAL "b" OR NOT name2 STREQUAL "c")
    message(FATAL_ERROR "Manifest order is not description order: ${valid_out}")
endif()
string(JSON frames_out GET "${valid_out}" assets 0 measures frames)
string(JSON lufs_out GET "${valid_out}" assets 0 measures integratedLufs)
string(JSON channels_b GET "${valid_out}" assets 1 measures channels)
string(JSON loop_frames GET "${valid_out}" assets 2 measures loopFrames)
if(NOT channels_b EQUAL 1 OR NOT loop_frames EQUAL 48000 OR frames_out LESS 400 OR lufs_out STREQUAL "null")
    message(FATAL_ERROR "Unexpected measures: ${valid_out}")
endif()
foreach(pair "a.wav;0" "b.ogg;1" "loop.wav;2")
    list(GET pair 0 file_name)
    list(GET pair 1 asset_index)
    if(NOT EXISTS "${WORK}/out-valid/${file_name}")
        message(FATAL_ERROR "Missing batch output ${file_name}")
    endif()
    string(JSON asset_sha GET "${valid_out}" assets ${asset_index} sha256)
    file(SHA256 "${WORK}/out-valid/${file_name}" actual_sha)
    if(NOT asset_sha STREQUAL actual_sha)
        message(FATAL_ERROR "Manifest sha256 does not match ${file_name}: ${asset_sha} vs ${actual_sha}")
    endif()
endforeach()
if(NOT EXISTS "${WORK}/out-valid/manifest.json")
    message(FATAL_ERROR "Batch did not write manifest.json")
endif()
file(SHA256 "${WORK}/out-valid/manifest.json" manifest_before)
file(SHA256 "${WORK}/out-valid/a.wav" a_before)
file(SHA256 "${WORK}/out-valid/b.ogg" b_before)
file(SHA256 "${WORK}/out-valid/loop.wav" loop_before)

run_batch(parallel_out parallel_status "${valid_json}" --jobs 2 --overwrite)
if(NOT parallel_status EQUAL 0)
    message(FATAL_ERROR "parallel batch failed (${parallel_status}): ${parallel_out_stderr}")
endif()
file(SHA256 "${WORK}/out-valid/manifest.json" manifest_after)
file(SHA256 "${WORK}/out-valid/a.wav" a_after)
file(SHA256 "${WORK}/out-valid/b.ogg" b_after)
file(SHA256 "${WORK}/out-valid/loop.wav" loop_after)
if(NOT manifest_before STREQUAL manifest_after OR NOT a_before STREQUAL a_after OR NOT b_before STREQUAL b_after OR NOT loop_before STREQUAL loop_after)
    message(FATAL_ERROR "parallel rerun changed manifest or files")
endif()
string(JSON parallel_status_json GET "${parallel_out}" status)
if(NOT parallel_status_json STREQUAL "ok")
    message(FATAL_ERROR "parallel manifest status: ${parallel_out}")
endif()

set(partial_json "${WORK}/work/partial.json")
file(WRITE "${partial_json}" "{
  \"version\": 1,
  \"output\": \"${WORK_PATH}/out-partial\",
  \"assets\": [
    {\"name\": \"bad\", \"script\": \"${WORK_PATH}/work/fail.lua\", \"seed\": 3, \"fileName\": \"bad.wav\"},
    {\"name\": \"good\", \"script\": \"${WORK_PATH}/work/tone.lua\", \"seed\": 4, \"fileName\": \"good.wav\", \"tail\": \"trim\"}
  ]
}\n")
run_batch(partial_out partial_status "${partial_json}")
if(partial_status EQUAL 0)
    message(FATAL_ERROR "partial batch unexpectedly succeeded")
endif()
string(JSON partial_state GET "${partial_out}" status)
string(JSON partial_failed GET "${partial_out}" counts failed)
string(JSON partial_ok GET "${partial_out}" counts ok)
string(JSON bad_status GET "${partial_out}" assets 0 status)
string(JSON bad_code GET "${partial_out}" assets 0 error code)
string(JSON good_status GET "${partial_out}" assets 1 status)
if(NOT partial_state STREQUAL "partial" OR NOT partial_failed EQUAL 1 OR NOT partial_ok EQUAL 1
   OR NOT bad_status STREQUAL "error" OR NOT bad_code STREQUAL "script_error" OR NOT good_status STREQUAL "ok")
    message(FATAL_ERROR "Unexpected partial manifest: ${partial_out}")
endif()
if(EXISTS "${WORK}/out-partial/bad.wav" OR NOT EXISTS "${WORK}/out-partial/good.wav" OR NOT EXISTS "${WORK}/out-partial/manifest.json")
    message(FATAL_ERROR "Partial batch left wrong files")
endif()

set(conflict_out_dir "${WORK}/out-conflict")
file(MAKE_DIRECTORY "${conflict_out_dir}")
file(WRITE "${conflict_out_dir}/a.wav" "OLD")
set(conflict_json "${WORK}/work/conflict.json")
file(WRITE "${conflict_json}" "{
  \"version\": 1,
  \"output\": \"${WORK_PATH}/out-conflict\",
  \"assets\": [
    {\"name\": \"a\", \"script\": \"${WORK_PATH}/work/tone.lua\", \"seed\": 1, \"fileName\": \"a.wav\", \"tail\": \"trim\"},
    {\"name\": \"b\", \"script\": \"${WORK_PATH}/work/tone.lua\", \"seed\": 2, \"fileName\": \"b.wav\", \"tail\": \"trim\"}
  ]
}\n")
run_batch(conflict_out conflict_status "${conflict_json}")
if(conflict_status EQUAL 0)
    message(FATAL_ERROR "conflict batch unexpectedly succeeded")
endif()
string(JSON conflict_state GET "${conflict_out}" status)
string(JSON conflict_code GET "${conflict_out}" assets 0 error code)
string(JSON conflict_b GET "${conflict_out}" assets 1 status)
file(READ "${conflict_out_dir}/a.wav" kept_old)
if(NOT conflict_state STREQUAL "partial" OR NOT conflict_code STREQUAL "conflict" OR NOT conflict_b STREQUAL "ok" OR NOT kept_old STREQUAL "OLD")
    message(FATAL_ERROR "Conflict handling failed: ${conflict_out}, kept=${kept_old}")
endif()
if(NOT EXISTS "${conflict_out_dir}/b.wav" OR NOT EXISTS "${conflict_out_dir}/manifest.json")
    message(FATAL_ERROR "Conflict batch did not finish the other asset")
endif()
run_batch(overwrite_out overwrite_status "${conflict_json}" --overwrite)
if(NOT overwrite_status EQUAL 0)
    message(FATAL_ERROR "overwrite batch failed: ${overwrite_out_stderr}")
endif()
string(JSON overwrite_state GET "${overwrite_out}" status)
file(READ "${conflict_out_dir}/a.wav" replaced_old HEX)
string(FIND "${overwrite_out}" "\"error\":null" has_null_error)
if(NOT overwrite_state STREQUAL "ok" OR has_null_error EQUAL -1 OR replaced_old STREQUAL "4f4c44" OR replaced_old STREQUAL "4f4c440a")
    message(FATAL_ERROR "Overwrite batch did not replace the old file: ${overwrite_out}")
endif()

set(invalid_dir "${WORK}/out-invalid")
set(invalid_json "${WORK}/work/invalid.json")
file(WRITE "${invalid_json}" "{
  \"version\": 2,
  \"output\": \"${WORK_PATH}/out-invalid\",
  \"unknownTop\": true,
  \"assets\": [
    {\"name\": \"a\", \"script\": \"${WORK_PATH}/work/tone.lua\", \"fileName\": \"../escape.wav\", \"fileFormat\": \"bogus\", \"format\": \"pcm99\", \"rate\": 123, \"tail\": \"sideways\", \"mono\": \"yes\", \"seed\": -1, \"unknownAsset\": 1},
    {\"script\": \"${WORK_PATH}/work/missing.lua\", \"fileName\": \"same.wav\", \"loudness\": -18, \"peak\": -6},
    {\"script\": \"${WORK_PATH}/work/tone.lua\", \"fileName\": \"same.wav\"}
  ]
}\n")
run_batch(invalid_out invalid_status "${invalid_json}")
if(invalid_status EQUAL 0)
    message(FATAL_ERROR "invalid description unexpectedly succeeded")
endif()
foreach(needle "unknownTop" "assets[0].fileName" "assets[0].fileFormat" "assets[0].format" "assets[0].rate" "assets[0].tail" "assets[0].mono" "assets[0].seed" "assets[0].unknownAsset" "assets[1].script" "assets[1].loudness" "assets[2].fileName")
    string(FIND "${invalid_out_stderr}" "${needle}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "Invalid description error list is missing ${needle}:\n${invalid_out_stderr}")
    endif()
endforeach()
if(EXISTS "${invalid_dir}")
    message(FATAL_ERROR "Invalid description created an output folder")
endif()

run_batch(usage_out usage_status "${valid_json}" --jobs 0)
if(NOT usage_status EQUAL 2)
    message(FATAL_ERROR "Expected usage exit 2 for --jobs 0, got ${usage_status}")
endif()
