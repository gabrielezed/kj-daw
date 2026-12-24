#pragma once

#include "DeviceControl.hpp"
#include "KeyPanel.hpp"
#include "StepBank.hpp"

namespace kj::ui {

// Editor of a processor insert that brings none of its own, built from the provider's descriptors.
// Every control commits one `inserts.set-parameter`; drawing over the steps of a bank commits them together.
class EffectEditor final : public juce::Component {
public:
    using Write = std::function<void(StepBank::Changes)>;

    // `write_key` commits `inserts.set-key` for an effect with a key input.
    EffectEditor(Theme& appearance, const InstrumentProvider& source, Write write, std::function<void(InsertKey)> write_key)
        : provider(source), panels(appearance) {
        setTitle(juce::String(std::string(provider.name)) + " controls");
        addAndMakeVisible(panels);
        for (const auto& descriptor : provider.parameters) {
            if (!descriptor.bank.empty()) {
                const auto title = juce::String(std::string(descriptor.bank));
                auto bank = std::ranges::find(banks, title, &Bank::first);
                if (bank == banks.end()) {
                    banks.emplace_back(title, std::make_unique<StepBank>(appearance, title, write));
                    bank = std::prev(banks.end());
                    bank->second->setTooltip(juce::String(std::string(descriptor.description)));
                    panels.addAndMakeVisible(*bank->second);
                }
                bank->second->add(descriptor);
                continue;
            }
            auto& field = *fields.emplace_back(std::make_unique<Field>(descriptor));
            const auto label = juce::String(std::string(descriptor.label));
            field.label.setText(label, juce::dontSendNotification);
            field.label.setJustificationType(juce::Justification::centredTop);
            field.label.setFont(font(11.5f));
            field.label.setColour(juce::Label::textColourId, appearance.colors.muted);
            const bool heard = provider.in_place_changes && !descriptor.restarts;
            field.control = make_device_control(descriptor, appearance, cell - 6, [this] { ++drags; },
                [this, write, heard, id = std::string(descriptor.id)](ParameterValue value, bool dragged) {
                    if (dragged && !std::exchange(drags, 0)) return; // The drag was abandoned.
                    write({{id, value}});
                    // After a commit there is nothing to take back. A rejected one returns to the saved value.
                    if (dragged && heard && hear) hear({}, nullptr);
                },
                !heard ? std::function<void(const ParameterValue*)>{} : [this, id = std::string(descriptor.id)](const ParameterValue* value) {
                    if (!value) {
                        abandon_drag();
                        if (refresh) refresh();
                    } else if (drags && hear) hear(id, value);
                });
            field.control.component->setTitle(label);
            if (auto* tip = dynamic_cast<juce::SettableTooltipClient*>(field.control.component.get()))
                tip->setTooltip(juce::String(std::string(descriptor.description)));
            panels.addAndMakeVisible(field.label);
            panels.addAndMakeVisible(*field.control.component);
        }
        if (provider.key_input) {
            key = std::make_unique<KeyPanel>(appearance, std::move(write_key));
            panels.addAndMakeVisible(*key);
        }
        resize();
    }

    // Plays a value of an effect that is edited in place while its knob moves. Null returns to the committed value.
    std::function<void(std::string_view, const ParameterValue*)> hear;
    std::function<void()> refresh; // Shows the committed values again.

    // A drag that ends without its mouse release, because the window closed, commits nothing.
    void abandon_drag() {
        if (std::exchange(drags, 0) && hear) hear({}, nullptr);
    }

    void show_key(std::vector<KeyPanel::Source> sources, InsertKey value) {
        if (key) key->show(std::move(sources), value);
    }

    void show(const DeviceState& state) {
        for (auto& field : fields)
            if (const auto* value = device_value(state, field->descriptor.id)) field->control.update(*value);
        for (auto& bank : banks) bank.second->show(state);
        resize();
    }

    void resized() override {
        panels.setBounds(getLocalBounds().reduced(10));
        auto area = panels.getLocalBounds();
        panels.panels.clear();
        if (key) {
            key->setBounds(area.removeFromBottom(KeyPanel::height));
            panels.panels.push_back({key->getBounds(), "Sidechain"});
            area.removeFromBottom(key_gap);
        }
        panels.panels.insert(panels.panels.begin(), {area, juce::String(std::string(provider.name))});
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
        auto y = top + 114;
        for (auto& bank : banks) {
            const auto width = bank.second->shown() * StepBank::step_width;
            bank.second->setBounds((panels.getWidth() - width) / 2, y, width, bank_height - 12);
            y += bank_height;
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
    using Bank = std::pair<juce::String, std::unique_ptr<StepBank>>;
    // A pattern that shows more or fewer steps changes the size of the panel.
    void resize() {
        int width = 0;
        for (const auto& field : fields) width += span(*field);
        for (const auto& bank : banks) width = std::max(width, bank.second->shown() * StepBank::step_width);
        setSize(std::max(300, width + 40), ControlPanels::header + 118 + 20 + static_cast<int>(banks.size()) * bank_height +
                                             (key ? KeyPanel::height + key_gap : 0));
    }
    static constexpr int cell = 84, bank_height = 118, key_gap = 8;
    static int span(const Field& field) { return field.descriptor.kind == ParameterKind::choice ? 130 : cell; }
    const InstrumentProvider& provider;
    int drags{};
    ControlPanels panels;
    std::vector<std::unique_ptr<Field>> fields;
    std::vector<Bank> banks;
    std::unique_ptr<KeyPanel> key;
};

} // namespace kj::ui
