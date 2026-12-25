file(GLOB_RECURSE sources LIST_DIRECTORIES false
    "${SOURCE}/modules/*.cpp" "${SOURCE}/modules/*.hpp" "${SOURCE}/services/mcp-worker/cmd/*.go"
    "${SOURCE}/services/mcp-worker/internal/*.go")
foreach(path IN LISTS sources)
    file(RELATIVE_PATH relative "${SOURCE}" "${path}")
    if(relative MATCHES "^modules/compatibility/(legacy_instruments[.]cpp|include/kj/legacy_instruments[.]hpp)$" OR
       relative MATCHES "^modules/api/legacy_device_api[.](cpp|hpp)$")
        continue()
    endif()
    file(READ "${path}" contents)
    if(contents MATCHES "#[ \t]*include[^\n]*(kj/native/|providers/|kj/composition[.]hpp|test_provider)" OR
       contents MATCHES "(kj[.](reference-sine|poly-synth|sampler|wave-synth|drum)|test[.](pulse|memory|affine)|Steinberg::|juce::VST3|pluginterfaces/vst/|SetSynthParameter|SynthConfig|synth_parameters|InstrumentType::)" OR
       contents MATCHES "(constexpr|const)[ \t]+(kj::)?InstrumentProvider[ \t]+[A-Za-z0-9_]+[ \t]*[{]" OR
       contents MATCHES "[.]instrument[.]type[ \t]*(==|!=)[ \t]*\"")
        message(FATAL_ERROR "Concrete provider coupling in ${relative}")
    endif()
endforeach()
