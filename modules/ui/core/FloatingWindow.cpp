#include "FloatingWindow.hpp"

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace kj::ui {
namespace {
juce::Component::SafePointer<juce::Component> main_window;

class FocusFollower final : public juce::FocusChangeListener {
public:
    // A new alert, dialog or file window takes focus when it opens.
    void globalFocusChanged(juce::Component*) override { float_all_over_main(); }
};
FocusFollower follower;
bool following{};
}

void set_main_window(juce::Component* main) {
    main_window = main;
    auto& desktop = juce::Desktop::getInstance();
    if (main && !following) desktop.addFocusChangeListener(&follower);
    if (!main && following) desktop.removeFocusChangeListener(&follower);
    following = main != nullptr;
}

void activate_main_window() {
    if (!main_window) return;
    main_window->toFront(true);
#if JUCE_WINDOWS
    if (auto* peer = main_window->getPeer())
        SetForegroundWindow(static_cast<HWND>(peer->getNativeHandle()));
#endif
}

void float_over_main(juce::Component& window) {
#if JUCE_WINDOWS
    auto* owner_peer = main_window ? main_window->getPeer() : nullptr;
    auto* peer = window.getPeer();
    if (!owner_peer || !peer || peer == owner_peer) return;
    const auto hwnd = static_cast<HWND>(peer->getNativeHandle());
    const auto owner = static_cast<HWND>(owner_peer->getNativeHandle());
    if (!hwnd || !owner || (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD)) return;
    if (reinterpret_cast<HWND>(GetWindowLongPtrW(hwnd, GWLP_HWNDPARENT)) != owner)
        SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner));
    // An owned window without these styles keeps a normal caption and has no taskbar or Alt+Tab entry. The taskbar
    // reads them when a window is shown. A visible tool window is already out of Alt+Tab and keeps its style; a
    // visible window that still has a taskbar button is shown again once to drop it.
    const auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const auto plain = style & ~static_cast<LONG_PTR>(WS_EX_APPWINDOW | WS_EX_TOOLWINDOW);
    const auto visible = IsWindowVisible(hwnd) != FALSE;
    if (plain == style || (visible && !(style & WS_EX_APPWINDOW))) return;
    if (visible) ShowWindow(hwnd, SW_HIDE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, plain);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    if (visible) ShowWindow(hwnd, SW_SHOWNA);
#else
    juce::ignoreUnused(window);
#endif
}

void float_all_over_main() {
    if (!main_window) return;
    auto& desktop = juce::Desktop::getInstance();
    for (int i = 0; i < desktop.getNumComponents(); ++i) {
        auto* component = desktop.getComponent(i);
        const auto* peer = component ? component->getPeer() : nullptr;
        if (!peer || component == main_window.getComponent() ||
            (peer->getStyleFlags() & juce::ComponentPeer::windowIsTemporary)) continue;
        float_over_main(*component);
    }
}

} // namespace kj::ui
