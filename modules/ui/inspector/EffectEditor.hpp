#pragma once

#include "DeviceControl.hpp"

namespace kj::ui {

// Editor of a processor insert that brings none of its own, built from the provider's descriptors.
// Every control commits one `inserts.set-parameter`.
class EffectEditor final : public juce::Component {
public:
    using Write = std::function<void(const std::string& parameter, ParameterValue)>;

    EffectEditor(Theme& appearance, const InstrumentProvider& source, Write write) : provider(source), panels(appearance) {
        setTitle(juce::String(std::string(provider.name)) + " controls");
        addAndMakeVisible(panels);
        for (const auto& descriptor : provider.parameters) {
            auto& field = *fields.emplace_back(std::make_unique<Field>(descriptor));
            const auto label = juce::String(std::string(descriptor.label));
            field.label.setText(label, juce::dontSendNotification);
            field.label.setJustificationType(juce::Justification::centredTop);
            field.label.setFont(font(11.5f));
            field.label.setColour(juce::Label::textColourId, appearance.colors.muted);
            field.control = make_device_control(descriptor, appearance, cell - 6, [] {},
                [write, id = std::string(descriptor.id)](ParameterValue value, bool) { write(id, value); });
            field.control.component->setTitle(label);
            if (auto* tip = dynamic_cast<juce::SettableTooltipClient*>(field.control.component.get()))
                tip->setTooltip(juce::String(std::string(descriptor.description)));
            panels.addAndMakeVisible(field.label);
            panels.addAndMakeVisible(*field.control.component);
        }
        int width = 0;
        for (const auto& field : fields) width += span(*field);
        setSize(std::max(300, width + 40), ControlPanels::header + 118 + 20);
    }

    void show(const DeviceState& state) {
        for (auto& field : fields)
            if (const auto* value = device_value(state, field->descriptor.id)) field->control.update(*value);
    }

    void resized() override {
        panels.setBounds(getLocalBounds().reduced(10));
        panels.panels = {{panels.getLocalBounds(), juce::String(std::string(provider.name))}};
        int total = 0;
        for (const auto& field : fields) total += span(*field);
        auto x = (panels.getWidth() - total) / 2;
        const auto top = ControlPanels::header + 8;
        for (auto& field : fields) {
            const juce::Rectangle<int> area(x, top, span(*field), 104);
            field->control.component->setBounds(field->descriptor.kind == ParameterKind::choice
                ? area.withHeight(76).withSizeKeepingCentre(area.getWidth() - 12, 26) : area.withHeight(76).reduced(2, 0));
            field->label.setBounds(area.withTop(top + 78).reduced(1, 0));
            x += area.getWidth();
        }
    }

    void paint(juce::Graphics& g) override { g.fillAll(findColour(juce::ResizableWindow::backgroundColourId)); }

private:
    struct Field {
        explicit Field(const ParameterDescriptor& metadata) : descriptor(metadata) {}
        const ParameterDescriptor& descriptor;
        juce::Label label;
        DeviceControl control;
    };
    static constexpr int cell = 84;
    static int span(const Field& field) { return field.descriptor.kind == ParameterKind::choice ? 130 : cell; }
    const InstrumentProvider& provider;
    ControlPanels panels;
    std::vector<std::unique_ptr<Field>> fields;
};

} // namespace kj::ui
