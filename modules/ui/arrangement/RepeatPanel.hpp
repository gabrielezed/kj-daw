#pragma once

#include "../inspector/DeviceControl.hpp"

namespace kj::ui {

// #222: copies of one audio item at a fixed step, each a little higher, lower, louder or softer than the one before.
class RepeatPanel final : public juce::Component {
    Theme& theme;

public:
    struct Repeat {
        std::uint32_t count;
        Tick step;
        int pitch, gain; // Cents and centi-dB that each copy adds.
    };
    std::function<bool(const Repeat&)> apply; // False keeps the panel open.

    RepeatPanel(Theme& appearance, std::int64_t bar, std::int64_t grid) : theme(appearance) {
        setTitle("Repeat item");
        const auto knob = [this](const ParameterDescriptor& descriptor, double& value) {
            auto control = make_device_control(descriptor, theme, 76, [] {}, [&value](const ParameterValue& next, bool) {
                value = std::holds_alternative<double>(next) ? std::get<double>(next) : static_cast<double>(std::get<std::int32_t>(next));
            });
            control.component->setTitle(juce::String(std::string(descriptor.label)));
            static_cast<juce::Slider&>(*control.component).setTooltip(juce::String(std::string(descriptor.description)));
            addAndMakeVisible(*control.component);
            return control;
        };
        copies = knob(copies_descriptor, count);
        copies.update(std::int32_t{8});
        pitch = knob(pitch_descriptor, semitones);
        pitch.update(0.0);
        gain = knob(gain_descriptor, decibels);
        gain.update(0.0);
        steps = {{"1 bar", bar}, {"1/2", 1920}, {"1/4", 960}, {"1/8", 480}, {"1/8 triplet", 320}, {"1/16", 240}, {"1/16 triplet", 160}, {"1/32", 120}, {"1/64", 60}};
        for (std::size_t i = 0; i < steps.size(); ++i) {
            step.addItem(steps[i].first, static_cast<int>(i) + 1);
            if (steps[i].second == grid) step.setSelectedId(static_cast<int>(i) + 1, juce::dontSendNotification);
        }
        if (!step.getSelectedId()) step.setSelectedId(6, juce::dontSendNotification);
        step.setTitle("Step between copies");
        step.setTooltip("Time from one copy to the next. The snap points stay this far apart");
        repeat.setTooltip("Adds the copies after this item in one undo step");
        repeat.onClick = [this] {
            const auto ticks = steps[static_cast<std::size_t>(step.getSelectedId() - 1)].second;
            const Repeat request{static_cast<std::uint32_t>(std::lround(count)), {ticks},
                                 static_cast<int>(std::lround(semitones * 100)), static_cast<int>(std::lround(decibels * 100))};
            if (!apply || !apply(request)) return;
            if (auto* box = findParentComponentOfClass<juce::CallOutBox>()) box->dismiss();
        };
        panels.setInterceptsMouseClicks(false, false);
        for (auto* part : std::initializer_list<juce::Component*>{&panels, &step, &repeat}) addAndMakeVisible(part);
        panels.toBack();
        setSize(388, 172);
    }

    void paint(juce::Graphics& g) override { g.fillAll(theme.colors.panel); }
    void paintOverChildren(juce::Graphics& g) override {
        const auto caption = [&](juce::Rectangle<int> control, const char* name) {
            text(g, name, {control.getX() - 6, control.getY() - 19, control.getWidth() + 12, 16}, theme.colors.muted, 12, false,
                 juce::Justification::centred);
        };
        caption(copies.component->getBounds(), "Copies");
        caption(pitch.component->getBounds(), "Pitch each");
        caption(gain.component->getBounds(), "Gain each");
        caption(step.getBounds(), "Step");
    }
    void resized() override {
        panels.setBounds(getLocalBounds());
        panels.panels = {{getLocalBounds().reduced(10), "Repeat"}};
        copies.component->setBounds(20, 62, 78, 92);
        pitch.component->setBounds(102, 62, 78, 92);
        gain.component->setBounds(184, 62, 78, 92);
        step.setBounds(272, 66, 98, 24);
        repeat.setBounds(272, 120, 98, 26);
    }

    juce::ComboBox step;
    juce::TextButton repeat{"REPEAT"};
    double count{8}, semitones{}, decibels{};

private:
    static constexpr ParameterDescriptor copies_descriptor{"copies", "Copies", "", ParameterKind::integer, 1, 64, 1, std::int32_t{8},
        {}, {}, {}, "How many copies follow this item"};
    static constexpr ParameterDescriptor pitch_descriptor{"pitch", "Pitch of each copy", "st", ParameterKind::continuous, -12, 12, 0.01, 0.0,
        {}, {}, {}, "Semitones that each copy adds to the one before it"};
    static constexpr ParameterDescriptor gain_descriptor{"gain", "Gain of each copy", "dB", ParameterKind::continuous, -12, 12, 0.1, 0.0,
        {}, {}, {}, "Level that each copy adds to the one before it"};
    ControlPanels panels{theme};
    DeviceControl copies, pitch, gain;
    std::vector<std::pair<juce::String, std::int64_t>> steps;
};

} // namespace kj::ui
