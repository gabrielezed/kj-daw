#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "fixture_common.hpp"
#include "../../providers/clap/clap_library.hpp"
#include <kj/devices.hpp>
#include <juce_core/juce_core.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace kj::clap_test {

inline void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Function>
void rejects(Function operation, ErrorCode expected, const char* message) {
    try { operation(); }
    catch (const Error& error) {
        require(error.code == expected, error.what());
        return;
    }
    throw std::runtime_error(message);
}

inline bool copy_exact(const juce::File& source, const juce::File& target) {
    juce::MemoryBlock bytes;
    return source.loadFileAsData(bytes) && bytes.getSize() > 0 &&
           target.replaceWithData(bytes.getData(), bytes.getSize());
}

inline bool move_exact(const juce::File& source, const juce::File& target) {
    return copy_exact(source, target) && source.deleteFile();
}

inline juce::File copy_variant(const juce::File& source, const juce::File& directory, const char* name) {
    const auto target = directory.getChildFile(name);
    require(copy_exact(source, target), "Could not copy a CLAP fixture variant");
    return target;
}

struct FixtureView {
    std::vector<double> parameters;
    float trim{};
    clap_fixture::Diagnostics diagnostics;
};

inline FixtureView decode_fixture(const kj::DeviceState& state) {
    require(state.opaque.size() >= 120, "CLAP state envelope is missing");
    const auto payload = state.opaque.view().subspan(120);
    FixtureView view;
    require(clap_fixture::decode_fixture_state(payload.data(), payload.size(), view.parameters, &view.trim,
                                               &view.diagnostics),
            "CLAP fixture state payload is invalid");
    return view;
}

inline std::array<std::uint8_t, 64> state_digest(const kj::DeviceState& state) {
    require(state.opaque.size() >= 64, "CLAP state envelope lacks a digest");
    std::array<std::uint8_t, 64> digest{};
    std::ranges::copy(state.opaque.view().first(64), digest.begin());
    return digest;
}

} // namespace kj::clap_test
