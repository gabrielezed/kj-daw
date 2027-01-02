#pragma once

#include "editor_protocol.hpp"
#include "effect_channel.hpp"
#include "internal.hpp"
#include "../common/editor_channel.hpp"

namespace kj::vst3::isolation::presentation {
using ::kj::hosting::presentation::Restore;
using ::kj::hosting::presentation::MonitorBlock;
using ::kj::hosting::presentation::Monitor;
using ::kj::hosting::presentation::Mailbox;
using ::kj::hosting::presentation::Mapping;
using ::kj::hosting::presentation::is_above;
using ::kj::hosting::presentation::has_foreground;
using ::kj::hosting::presentation::Connection;
using ::kj::hosting::presentation::Opening;
using ::kj::hosting::presentation::retire;
using ::kj::hosting::presentation::launch;
using ::kj::hosting::presentation::open;
using ::kj::hosting::read_text;
using ::kj::hosting::decode;

inline Opening launch(const ScanEntry& entry, DeviceState state, HWND main) {
    return ::kj::hosting::presentation::launch(target_of(entry), std::move(state), main);
}

inline EditorSession open(const ScanEntry& entry, const DeviceState& state, HWND main,
    std::function<void(const DeviceState&, const std::optional<DeviceParameter>&)> validate_state,
    std::function<void(DeviceState, std::optional<DeviceParameter>)> commit,
    std::function<void()> audition, std::function<void(juce::String)> report) {
    return ::kj::hosting::presentation::open(target_of(entry), state, main, std::move(validate_state),
        std::move(commit), std::move(audition), std::move(report));
}

int run_window(::kj::vst3::Host&, const juce::String&, const DeviceState&, const Start&, ::kj::hosting::Shared&,
               HANDLE, HANDLE, HANDLE);
} // namespace kj::vst3::isolation::presentation
