#pragma once

#include "../theme/Theme.hpp"

#include <functional>

namespace kj::ui {

// Asks for one line of text in a dialog over `owner`. Nothing happens when the musician cancels or the owner is gone.
inline void ask_text(juce::Component& owner, Theme& theme, const juce::String& title, const juce::String& message, const juce::String& field,
                     const juce::String& initial, std::function<void(const std::string&)> submit) {
    auto* dialog = new juce::AlertWindow(title, message, juce::MessageBoxIconType::NoIcon, &owner);
    dialog->setLookAndFeel(&theme);
    dialog->addTextEditor("value", initial, field);
    dialog->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    const juce::Component::SafePointer<juce::Component> guard(&owner);
    const juce::Component::SafePointer<juce::AlertWindow> window(dialog);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([guard, window, submit = std::move(submit)](int result) {
        if (result == 1 && guard && window) submit(window->getTextEditorContents("value").trim().toStdString());
    }), true);
}

} // namespace kj::ui
