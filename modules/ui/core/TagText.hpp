#pragma once

#include <kj/project.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

namespace kj::ui {

// ADR-105: how a panel shows the label and the last preset of a device.
struct TagText {
    juce::String shown;   // The label, or the preset without one. Empty when the device has neither.
    juce::String details; // For a tooltip.
    bool outdated{};      // The settings changed after the shown words were written.

    TagText() = default;
    TagText(const DeviceTags& tags, const SettingsMark& now) {
        const auto add = [&](const char* kind, const DeviceTag& tag) {
            if (tag.text.empty()) return;
            const auto words = juce::String::fromUTF8(tag.text.c_str());
            const bool old = tag.mark != now;
            if (shown.isEmpty()) {
                shown = words;
                outdated = old;
            }
            if (details.isNotEmpty()) details << "\n";
            details << kind << words;
            if (old) details << (tag.mark.hidden != now.hidden
                ? "\nThe plug-in's own settings changed since then. This may be out of date."
                : "\nThe parameters changed since then. This may be out of date.");
        };
        add("Label: ", tags.label);
        add("Last preset: ", tags.preset);
    }
};

} // namespace kj::ui
