#pragma once

#include "SettingsPanel.hpp"
#include "../transport/MidiPorts.hpp"

namespace kj::ui {
class MidiSettings final : public SettingsSection {
    MidiPorts& ports;
    std::vector<MidiPorts::Row> shown_rows;
    std::vector<MidiOutputs::Row> shown_outputs;
    std::vector<std::unique_ptr<juce::Slider>> offsets;
    std::vector<std::unique_ptr<SettingsSwitch>> switches, clock_switches;
public:
    MidiSettings(Theme& appearance, MidiPorts& source) : SettingsSection(appearance, "MIDI"), ports(source) {
        entries = {{"MIDI inputs", "port keyboard controller enable activity", {}}, {"MIDI outputs", "synth offset latency enable clock", {}}};
        sync();
    }
    void restore() override {
        for (const auto& item : ports.outputs.rows) ports.outputs.configure(item, false, 0, false);
        for (const auto& item : ports.rows) if (item.enabled) ports.enable(item, false);
    }
    void sync() override {
        const auto& outputs = ports.outputs.rows;
        if (shown_rows == ports.rows && shown_outputs == outputs) return;
        // Activity must not replace the switch under a mouse press or keyboard focus.
        if (std::ranges::equal(shown_outputs, outputs, [](auto a, const auto& b) {
                a.active = b.active;
                a.offset = b.offset;
                return a == b;
            }) && std::ranges::equal(shown_rows, ports.rows, [](auto a, const auto& b) {
                a.active = b.active;
                return a == b;
            })) {
            shown_outputs = outputs;
            shown_rows = ports.rows;
            repaint();
            return;
        }
        shown_rows = ports.rows;
        shown_outputs = outputs;
        offsets.clear();
        switches.clear();
        clock_switches.clear();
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
        for (const auto& item : outputs) {
            const auto hint = !item.connected ? "Disconnected. Waiting for reconnection." :
                !item.enabled ? "Enable to send to this device." :
                !item.opened ? "Cannot open output. Close other MIDI apps." :
                "Negative sends earlier. Monitoring through KJ adds a round trip.";
            auto& control = *switches.emplace_back(std::make_unique<SettingsSwitch>(theme, "Out: " + juce::String(item.name), hint));
            auto& clock = *clock_switches.emplace_back(std::make_unique<SettingsSwitch>(theme, "Send clock", "Follow KJ tempo and transport on this output."));
            clock.lamp.setTitle("Send clock for " + juce::String(item.name));
            clock.lamp.setToggleState(item.clock, juce::dontSendNotification);
            auto& knob = *offsets.emplace_back(std::make_unique<juce::Slider>());
            knob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            knob.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 74, 18);
            knob.setTitle("MIDI output offset for " + juce::String(item.name));
            knob.setRange(-250, 250, 1);
            knob.setTextValueSuffix(" ms");
            knob.setValue(item.offset, juce::dontSendNotification);
            knob.onValueChange = [this, item, &knob, &control, &clock] {
                ports.outputs.configure(item, control.lamp.getToggleState(), static_cast<int>(knob.getValue()), clock.lamp.getToggleState());
            };
            clock.lamp.onClick = knob.onValueChange;
            control.lamp.setToggleState(item.enabled, juce::dontSendNotification);
            control.lamp.onClick = knob.onValueChange;
            back.addAndMakeVisible(control);
            back.addAndMakeVisible(knob);
            back.addAndMakeVisible(clock);
        }
        preferred_height = std::max(120, 60 + static_cast<int>(shown_rows.size()) * 50 + static_cast<int>(outputs.size()) * 72);
        resized();
        repaint();
    }
    void resized() override {
        back.setBounds(getLocalBounds());
        back.panels.clear();
        auto area = panel(getLocalBounds(), "MIDI Inputs and Outputs");
        for (std::size_t i = 0; i < switches.size(); ++i) {
            auto row = area.removeFromTop(i < shown_rows.size() ? 50 : 72).withTrimmedRight(20);
            if (i >= shown_rows.size()) {
                offsets[i-shown_rows.size()]->setBounds(row.removeFromRight(80));
                clock_switches[i-shown_rows.size()]->setBounds(row.removeFromRight(150));
            }
            switches[i]->setBounds(row);
        }
    }
    void paintOverChildren(juce::Graphics& g) override {
        if (switches.empty()) text(g, "No MIDI devices detected", getLocalBounds().reduced(18), theme.colors.muted, 14);
        for (std::size_t i = 0; i < switches.size(); ++i) {
            const bool lit = i < shown_rows.size() ? shown_rows[i].active : shown_outputs[i-shown_rows.size()].active;
            g.setColour(lit ? juce::Colours::limegreen : theme.colors.muted.withAlpha(0.35f));
            g.fillEllipse(static_cast<float>(getWidth()-30), static_cast<float>(switches[i]->getBounds().getCentreY()-5), 10.f, 10.f);
        }
    }
};
}
