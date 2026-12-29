#pragma once

#include <kj/devices.hpp>
#include <juce_gui_basics/juce_gui_basics.h>
#include <chrono>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

namespace kj::test {
inline HWND fixture_window(bool effect = false) {
    std::vector<DWORD> children;
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ParentProcessID == GetCurrentProcessId()) children.push_back(entry.th32ProcessID);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    struct Search { const std::vector<DWORD>& pids; juce::String title; HWND result{}; } search{children, effect ? "KJ ABI Effect" : "KJ ABI Instrument"};
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto& current = *reinterpret_cast<Search*>(data);
        DWORD pid{};
        GetWindowThreadProcessId(window, &pid);
        if (!IsWindowVisible(window) || std::ranges::find(current.pids, pid) == current.pids.end()) return TRUE;
        wchar_t title[256]{};
        if (GetWindowTextW(window, title, 256) && juce::String(title) == current.title) {
            current.result = window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.result;
}

// A key for the editor process, retrieved there before this returns: each sent message waits for one more look at the queue.
inline bool use_fixture(HWND window) {
    if (!PostMessageW(window, WM_KEYDOWN, VK_F24, 1)) return false;
    for (int i = 0; i < 40; ++i)
        if (!SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 200, nullptr)) return false;
    return true;
}

// Gestures (1, 2) speak for themselves. The other actions stand for a click, so the editor sees some input first (ADR-125).
inline bool edit_fixture_level(HWND window, UINT_PTR action, bool used = true) {
    if (!window) return false;
    if (used && action > 2) {
        DWORD process{};
        GetWindowThreadProcessId(window, &process);
        if (process != GetCurrentProcessId() && !use_fixture(window)) return false;
    }
    struct Request { UINT_PTR action; std::vector<HWND> handles; } request{action, {}};
    auto& candidates = request.handles;
    EnumChildWindows(window, [](HWND child, LPARAM values) -> BOOL {
        if (SetPropW(child, L"KJ ABI fixture: edit level", reinterpret_cast<HANDLE>(reinterpret_cast<Request*>(values)->action)))
            reinterpret_cast<Request*>(values)->handles.push_back(child);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&request));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (std::chrono::steady_clock::now() < deadline) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) throw std::runtime_error("Editor test was interrupted");
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (std::ranges::any_of(candidates, [](HWND h) { return !GetPropW(h, L"KJ ABI fixture: edit level"); })) {
            for (const auto handle : candidates) RemovePropW(handle, L"KJ ABI fixture: edit level");
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    for (const auto handle : candidates) RemovePropW(handle, L"KJ ABI fixture: edit level");
    return {};
}

inline bool edit_fixture_level(juce::DocumentWindow& window, UINT_PTR action) {
    return edit_fixture_level(static_cast<HWND>(window.getWindowHandle()), action);
}
} // namespace kj::test
