#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace kj::ui {

// Offers every key to one owner before the focused component and its parents, wherever the focus is inside `root`.
// A knob in a scrolling panel or a list would otherwise keep Page Up, and a floating panel stops letters.
// Fields that take text are left alone.
class KeyWatch final : private juce::FocusChangeListener, public juce::KeyListener {
public:
    explicit KeyWatch(juce::Component& window) : root(window) { juce::Desktop::getInstance().addFocusChangeListener(this); }
    ~KeyWatch() override {
        juce::Desktop::getInstance().removeFocusChangeListener(this);
        detach();
    }

    std::function<bool(const juce::KeyPress&)> pressed;
    std::function<void()> left; // The focus went to a text field, to another window or away from KJ.

    void follow(juce::Component* focused) {
        const auto* field = dynamic_cast<juce::TextInputTarget*>(focused);
        const bool inside = focused && (focused == &root || root.isParentOf(focused)) && !(field && field->isTextInputActive());
        if (!inside || focused != watched.getComponent()) detach();
        if (!inside) {
            if (left) left();
        } else if (!watched) {
            focused->addKeyListener(this);
            watched = focused;
        }
    }

    bool watches(const juce::Component* component) const { return component && watched.getComponent() == component; }
    bool keyPressed(const juce::KeyPress& key, juce::Component*) override { return pressed && pressed(key); }

private:
    void globalFocusChanged(juce::Component* focused) override { follow(focused); }
    void detach() {
        if (watched) watched->removeKeyListener(this);
        watched = nullptr;
    }
    juce::Component& root;
    juce::Component::SafePointer<juce::Component> watched;
};

} // namespace kj::ui
