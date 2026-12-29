#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace kj::ui {

// KJ keeps one entry on the taskbar and in Alt+Tab, like REAPER. Every other top-level window (FX chains, plug-in
// editors, dialogs and alerts) floats over the registered main window: it is owned by it, stays above it, minimises
// with it and has no taskbar or Alt+Tab entry of its own. Menus and call-outs are temporary windows already.
void set_main_window(juce::Component* main);
// Called only in response to a user: an activation outside the application, or the closing of a window that had the focus.
void activate_main_window();
// Applies the ownership to one window on the desktop. It is idempotent and does nothing without a main window.
void float_over_main(juce::Component& window);
// Applies it to every non-temporary desktop window other than the main window, such as alerts and dialogs.
void float_all_over_main();

constexpr int secondary_window_flags(int flags) { return flags & ~juce::ComponentPeer::windowAppearsOnTaskbar; }

// Alerts open without a taskbar entry. Install it as the default look and feel, or derive a theme from it.
template <class Base = juce::LookAndFeel_V4>
class SecondaryAlerts : public Base {
public:
    int getAlertBoxWindowFlags() override { return secondary_window_flags(Base::getAlertBoxWindowFlags()); }
};

class FloatingWindow : public juce::DocumentWindow {
public:
    FloatingWindow(const juce::String& title, juce::Colour background, int buttons)
        : DocumentWindow(title, background, buttons, false) {}
    int getDesktopWindowStyleFlags() const override {
        return secondary_window_flags(DocumentWindow::getDesktopWindowStyleFlags());
    }
    // Call after the title bar and resizing are configured, before setVisible.
    void place_on_desktop() {
        addToDesktop();
        float_over_main(*this);
    }
    void visibilityChanged() override {
        DocumentWindow::visibilityChanged();
        if (isOnDesktop()) float_over_main(*this);
    }
};

} // namespace kj::ui
