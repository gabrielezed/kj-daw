#pragma once

#include "SettingsPanel.hpp"
#include "../transport/MidiPorts.hpp"

namespace kj::ui {
class MidiSettings final : public SettingsSection {
    MidiPorts& ports;
    std::vector<MidiPorts::Row> shown_rows;
    std::vector<std::unique_ptr<SettingsSwitch>> switches;
public:
    MidiSettings(Theme& appearance, MidiPorts& source) : SettingsSection(appearance, "MIDI"), ports(source) {
        entries = {{"MIDI inputs", "port keyboard controller enable activity", {}}};
        sync();
    }
    void restore() override {
        for (const auto& item : ports.rows) if (item.enabled) ports.enable(item, false);
    }
    void sync() override {
        if (shown_rows == ports.rows) return;
        // Activity must not replace the switch under a mouse press or keyboard focus.
        if (std::ranges::equal(shown_rows, ports.rows, [](auto a, const auto& b) {
                a.active = b.active;
                return a == b;
            })) {
            shown_rows = ports.rows;
            repaint();
            return;
        }
        shown_rows = ports.rows;
        switches.clear();
        for (const auto& item : shown_rows) {
            const auto hint = !item.connected ? "Disconnected. Waiting for reconnection." :
                !item.enabled ? "Enable to play the selected track." :
                !item.opened ? "Cannot open input. Close other MIDI apps or disable another input (8 max)." :
                "Listening on the selected track.";
            auto& control = *switches.emplace_back(std::make_unique<SettingsSwitch>(theme, juce::String(item.name), hint));
            control.lamp.setToggleState(item.enabled, juce::dontSendNotification);
            control.lamp.onClick = [this, item] { ports.enable(item, !item.enabled); };
            back.addAndMakeVisible(control);
        }
        preferred_height = std::max(120, 60 + static_cast<int>(switches.size()) * 50);
        resized();
        repaint();
    }
    void resized() override {
        back.setBounds(getLocalBounds());
        back.panels.clear();
        auto area = panel(getLocalBounds(), "MIDI Inputs");
        for (auto& control : switches) control->setBounds(area.removeFromTop(50).withTrimmedRight(20));
    }
    void paintOverChildren(juce::Graphics& g) override {
        if (switches.empty()) text(g, "No MIDI inputs detected", getLocalBounds().reduced(18), theme.colors.muted, 14);
        for (std::size_t i = 0; i < switches.size(); ++i) {
            g.setColour(shown_rows[i].active ? juce::Colours::limegreen : theme.colors.muted.withAlpha(0.35f));
            g.fillEllipse(static_cast<float>(getWidth()-30), static_cast<float>(switches[i]->getBounds().getCentreY()-5), 10.f, 10.f);
        }
    }
};
}
