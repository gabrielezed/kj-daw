#pragma once

#include <kj/devices.hpp>
#include <juce_gui_basics/juce_gui_basics.h>
#include <chrono>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace kj::test {
inline std::optional<DeviceState> edit_fixture_level(juce::DocumentWindow& window,
                                               const std::function<std::optional<DeviceState>()>& pending) {
    std::vector<HWND> candidates;
    EnumChildWindows(static_cast<HWND>(window.getWindowHandle()), [](HWND child, LPARAM values) -> BOOL {
        if (SetPropW(child, L"KJ ABI fixture: edit level", reinterpret_cast<HANDLE>(1)))
            reinterpret_cast<std::vector<HWND>*>(values)->push_back(child);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&candidates));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (std::chrono::steady_clock::now() < deadline) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) throw std::runtime_error("Editor test was interrupted");
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (auto state = pending()) {
            for (const auto handle : candidates) RemovePropW(handle, L"KJ ABI fixture: edit level");
            return state;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    for (const auto handle : candidates) RemovePropW(handle, L"KJ ABI fixture: edit level");
    return {};
}

} // namespace kj::test
