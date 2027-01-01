#pragma once

#include "../theme/Theme.hpp"
#include "../core/WorkspaceState.hpp"

namespace kj::ui {

class RestartSwitch : public juce::TextButton {
protected:
    std::optional<juce::Colour> led;
    void paintButton(juce::Graphics& g, bool hover, bool down) override {
        const auto* theme = dynamic_cast<const Theme*>(&getLookAndFeel());
        const auto colors = theme ? theme->colors : palette(false);
        const auto panel = getLocalBounds().toFloat().reduced(1.f);
        g.setColour(colors.well);
        g.fillRoundedRectangle(panel, 5.f);
        g.setColour(hasKeyboardFocus(true) || hover ? colors.focus : colors.line);
        g.drawRoundedRectangle(panel, 5.f, 1.f);
        const auto colour = led.value_or(getButtonText() == "Restarting" ? colors.focus : colors.danger);
        const auto centre = panel.getCentreY();
        g.setColour(colour.withAlpha(0.25f));
        g.fillEllipse(6.f, centre - 7.f, 14.f, 14.f);
        g.setColour(colour);
        g.fillEllipse(9.f, centre - 4.f, 8.f, 8.f);
        g.setColour(juce::Colours::white.withAlpha(0.8f));
        g.fillEllipse(10.f, centre - 3.f, 3.f, 3.f);
        kj::ui::text(g, getButtonText(), getLocalBounds().withTrimmedLeft(19).translated(0, down ? 1 : 0),
             colors.ink, 12, true, juce::Justification::centred);
    }
};

class EditorSwitch final : public RestartSwitch {
public:
    bool update(std::span<const EditorRecord> records, std::uint64_t channel, std::uint64_t slot) {
        const auto editor = std::ranges::find_if(records, [&](const auto& r) {
            return r.channel == channel && r.slot == slot;
        });
        const bool changed = isVisible() != (editor != records.end());
        setVisible(editor != records.end());
        if (editor == records.end()) return changed;
        const auto phase = editor->phase;
        const auto* theme = dynamic_cast<const Theme*>(&getLookAndFeel());
        const auto colors = theme ? theme->colors : palette(false);
        led = phase == EditorPhase::open ? colors.accent : phase == EditorPhase::failed ? colors.danger : colors.focus;
        const auto label = phase == EditorPhase::unresponsive ? "Not responding" :
            phase == EditorPhase::failed ? "Editor failed" : phase == EditorPhase::opening ? "Opening" : "Editor open";
        setButtonText(label);
        setTitle(label);
        setTooltip(phase == EditorPhase::unresponsive ? "Close and discard uncommitted edits..." :
                   phase == EditorPhase::failed ? "Reopen from the last committed settings" : "Show editor");
        return changed;
    }
};

} // namespace kj::ui
