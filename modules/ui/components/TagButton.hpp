#pragma once

#include "../core/TagText.hpp"
#include "../core/WorkspaceState.hpp"
#include "AskText.hpp"

namespace kj::ui {

// The lamp and the words of a label (ADR-105). The lamp lights when the settings changed after the words were written.
inline void paint_tag(juce::Graphics& g, const TagText& tag, juce::Rectangle<int> area, juce::Colour ink, const Palette& colors,
                      juce::Justification align = juce::Justification::centredRight) {
    if (tag.outdated) {
        const auto lamp = area.removeFromRight(14).toFloat().withSizeKeepingCentre(8.0f, 8.0f);
        g.setColour(colors.focus.withAlpha(0.3f));
        g.fillEllipse(lamp.expanded(2.0f));
        g.setColour(colors.focus);
        g.fillEllipse(lamp);
        g.setColour(colors.backdrop);
        g.drawEllipse(lamp, 1.0f);
        area.removeFromRight(6);
    }
    text(g, tag.shown, area, ink, 12, false, align);
}

// Edits the label of one device. A plug-in window can hold changes that the project does not have yet, and a label
// describes the settings in the project, so those changes are applied first.
inline void ask_label(juce::Component& owner, Theme& theme, WorkspaceState& state, const DeviceTags& tags, Command command,
                      std::function<void(Command, Revision)> apply, std::function<void(const juce::String&)> report) {
    ask_text(owner, theme, "Device Label", "What KJ cannot read, such as the cabinet that this plug-in loaded.\nLeave it empty to remove the label.",
             "Label", juce::String::fromUTF8(tags.label.text.c_str()),
             [&state, generation = state.generation, command = std::move(command), apply = std::move(apply), report = std::move(report)](const std::string& words) mutable {
        try {
            if (state.generation != generation) throw Error(ErrorCode::conflict, "Another project is open. Write the label again");
            if (!state.apply_editors()) return;
            std::visit([&]<class T>(T& change) {
                if constexpr (std::is_same_v<T, SetDeviceLabel> || std::is_same_v<T, SetInsertLabel>) change.text = words;
            }, command);
            if (apply) apply(std::move(command), state.view.revision);
        } catch (const std::exception& e) { if (report) report(error_text(e)); }
    });
}

// Shows the label of a device and edits it with a click.
class TagButton final : public juce::Button {
public:
    explicit TagButton(Theme& appearance) : Button("Label"), theme(appearance) { setWantsKeyboardFocus(true); }

    void show(TagText next) {
        tag = std::move(next);
        setTitle(tag.shown.isEmpty() ? juce::String("Add label") : "Label " + tag.shown + (tag.outdated ? ", may be out of date" : ""));
        setTooltip(tag.shown.isEmpty() ? juce::String("Write what KJ cannot read, such as the cabinet that a plug-in loaded") : tag.details + "\nClick to edit the label.");
        repaint();
    }
    const TagText& shown() const noexcept { return tag; }

    void paintButton(juce::Graphics& g, bool hover, bool down) override {
        const auto& colors = theme.colors;
        const auto area = getLocalBounds().toFloat().reduced(1.0f);
        g.setColour(hover ? colors.well.interpolatedWith(colors.ink, down ? 0.16f : 0.08f) : colors.well);
        g.fillRoundedRectangle(area, 4.0f);
        g.setColour(hasKeyboardFocus(false) ? colors.focus : colors.line);
        g.drawRoundedRectangle(area, 4.0f, hasKeyboardFocus(false) ? 2.0f : 1.0f);
        auto words = tag;
        if (words.shown.isEmpty()) words.shown = "Add label...";
        paint_tag(g, words, getLocalBounds().reduced(8, 2), isEnabled() && tag.shown.isNotEmpty() ? colors.ink : colors.muted, colors,
                  juce::Justification::centredLeft);
    }

private:
    Theme& theme;
    TagText tag;
};

} // namespace kj::ui
