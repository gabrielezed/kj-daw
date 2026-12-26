#pragma once

#include "DevicePanel.hpp"
#include "KeyPanel.hpp"
#include "NotesPanel.hpp"
#include "StepBank.hpp"

namespace kj::ui {

// Editor of a processor insert that brings none of its own, built from the provider's descriptors.
// Every control commits one `inserts.set-parameter`; drawing over the steps of a bank commits them together.
class EffectEditor final : public juce::Component {
public:
    using Write = std::function<void(StepBank::Changes)>;

    // What only an editor with a running effect can offer to its panel.
    struct Links {
        std::function<void(std::vector<DeviceInvocation>)> invoke;
        std::function<void(std::string_view, const ParameterValue&)> listen;
        std::function<std::vector<DeviceParameter>()> listening;
        std::function<std::vector<DevicePanelHost::Channel>()> channels;
        std::function<void(std::uint64_t)> watch;
        // ADR-096: `bind` commits `inserts.bind-audio`, `load` imports a file and binds it in one step, `restore` asks for a missing file.
        std::function<void(std::string_view binding, AudioAssetId)> bind;
        std::function<void(std::string_view binding, std::optional<juce::File>)> load;
        std::function<void(AudioAssetId)> restore;
    };

    // `write_key` commits `inserts.set-key` for an effect with a key input, `write_notes` `inserts.set-notes` for one with notes.
    // An effect with a dedicated panel shows that instead of the generic controls.
    EffectEditor(Theme& appearance, const InstrumentProvider& source, Write writer, std::function<void(InsertKey)> write_key,
                 std::function<void(TrackId)> write_notes, const DevicePanels* dedicated = nullptr, Links links = {})
        : theme(appearance), provider(source), write(std::move(writer)), panels(appearance) {
        setTitle(juce::String(std::string(provider.name)) + " controls");
        addAndMakeVisible(panels);
        if (provider.key_input) key = std::make_unique<KeyPanel>(theme, std::move(write_key));
        if (provider.note_input) notes = std::make_unique<NotesPanel>(std::move(write_notes));
        for (const auto& binding : provider.audio_bindings)
            pickers.push_back(std::make_unique<AudioPicker>(theme, binding, AudioPicker::Actions{
                [bind = links.bind, id = binding.id](AudioAssetId asset) { if (bind) bind(id, asset); },
                [load = links.load, id = binding.id](std::optional<juce::File> file) { if (load) load(id, std::move(file)); },
                [restore = links.restore](AudioAssetId asset) { if (restore) restore(asset); }}));
        if (dedicated)
            panel = dedicated->make({
                .theme = theme,
                .provider = provider,
                .control = [this](std::string_view parameter, ControlLook look) -> juce::Component& {
                    const auto found = std::ranges::find(provider.parameters, parameter, &ParameterDescriptor::id);
                    jassert(found != provider.parameters.end());
                    return *add_field(*found, look).control.component;
                },
                .invoke = std::move(links.invoke),
                .preview = [this](const StepBank::Changes& changes) { preview(changes); },
                .write = [this](StepBank::Changes changes) {
                    write(std::move(changes));
                    if (hear) hear({}, nullptr);
                },
                .key = key.get(),
                .notes = notes.get(),
                .listen = std::move(links.listen),
                .listening = std::move(links.listening),
                .channels = std::move(links.channels),
                .watch = std::move(links.watch),
                .audio = [this](std::string_view binding) -> AudioPicker& {
                    const auto found = std::ranges::find_if(pickers, [&](const auto& picker) { return picker->binding().id == binding; });
                    jassert(found != pickers.end());
                    return **found;
                }});
        if (panel) {
            panels.addAndMakeVisible(*panel);
            resize();
            return;
        }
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
            auto& field = add_field(descriptor, ControlLook::standard);
            panels.addAndMakeVisible(field.label);
            panels.addAndMakeVisible(*field.control.component);
        }
        if (key) panels.addAndMakeVisible(*key);
        if (notes) panels.addAndMakeVisible(*notes);
        for (auto& picker : pickers) panels.addAndMakeVisible(*picker);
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
    void show_notes(const juce::String& own, std::vector<NotesPanel::Source> sources, TrackId value) {
        if (notes) notes->show(own, std::move(sources), value);
    }

    // The audio assets to choose from, and the ones that the effect uses.
    void show_audio(const Project& project, const DeviceState& state) {
        if (pickers.empty()) return;
        for (auto& picker : pickers) picker->show(project, bound_audio_asset(state, picker->binding().id));
        if (panel) panel->show_audio(available_device_audio(project, provider, state));
    }

    void show(const DeviceState& state) {
        for (auto& field : fields)
            if (const auto* value = device_value(state, field->descriptor.id)) field->control.update(*value);
        for (auto& bank : banks) bank.second->show(state);
        if (panel) panel->show(state);
        resize();
    }

    void measured(std::span<const ReadingFeed::Values> entries) { if (panel) panel->measured(entries); }
    void heard(std::size_t signal, std::span<const float> left, std::span<const float> right, unsigned rate) {
        if (panel) panel->heard(signal, left, right, rate);
    }

    void resized() override {
        panels.setBounds(getLocalBounds().reduced(10));
        auto area = panels.getLocalBounds();
        panels.panels.clear();
        if (panel) {
            panel->setTopLeftPosition(0, 0);
            return;
        }
        if (key) {
            key->setBounds(area.removeFromBottom(KeyPanel::height));
            panels.panels.push_back({key->getBounds(), "Sidechain"});
            area.removeFromBottom(key_gap);
        }
        if (notes) {
            notes->setBounds(area.removeFromBottom(NotesPanel::height));
            panels.panels.push_back({notes->getBounds(), "Notes"});
            area.removeFromBottom(key_gap);
        }
        if (!pickers.empty()) {
            auto place = area.removeFromBottom(audio_height());
            panels.panels.push_back({place, "Audio"});
            place = place.withTrimmedTop(ControlPanels::header + 8).reduced(12, 0);
            for (auto& picker : pickers) {
                picker->setBounds(place.removeFromTop(AudioPicker::height));
                place.removeFromTop(6);
            }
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
    Field& add_field(const ParameterDescriptor& descriptor, ControlLook look) {
        auto& field = *fields.emplace_back(std::make_unique<Field>(descriptor));
        const auto label = juce::String(std::string(descriptor.label));
        field.label.setText(label, juce::dontSendNotification);
        field.label.setJustificationType(juce::Justification::centredTop);
        field.label.setFont(font(11.5f));
        field.label.setColour(juce::Label::textColourId, theme.colors.muted);
        const bool heard = provider.in_place_changes && !descriptor.restarts;
        field.control = make_device_control(descriptor, theme, cell - 6, [this] { ++drags; },
            [this, heard, id = std::string(descriptor.id)](ParameterValue value, bool dragged) {
                if (dragged && !std::exchange(drags, 0)) return; // The drag was abandoned.
                write({{id, value}});
                // After a commit there is nothing to take back. A rejected one returns to the saved value.
                if (dragged && heard && hear) hear({}, nullptr);
            },
            [this, heard, id = std::string(descriptor.id)](const ParameterValue* value) {
                if (!value) {
                    abandon_drag();
                    if (refresh) refresh();
                } else if (drags) {
                    if (heard && hear) hear(id, value);
                    if (panel) panel->hear(id, *value);
                }
            }, look);
        field.control.component->setTitle(label);
        if (auto* tip = dynamic_cast<juce::SettableTooltipClient*>(field.control.component.get()))
            tip->setTooltip(juce::String(std::string(descriptor.description)));
        return field;
    }
    void preview(const StepBank::Changes& changes) {
        if (!provider.in_place_changes || !hear) return;
        if (changes.empty()) hear({}, nullptr);
        for (const auto& [id, value] : changes) hear(id, &value);
    }
    using Bank = std::pair<juce::String, std::unique_ptr<StepBank>>;
    // A pattern that shows more or fewer steps changes the size of the panel.
    void resize() {
        if (panel) {
            setSize(panel->getWidth() + 20, panel->getHeight() + 20);
            return;
        }
        int width = 0;
        for (const auto& field : fields) width += span(*field);
        for (const auto& bank : banks) width = std::max(width, bank.second->shown() * StepBank::step_width);
        setSize(std::max(300, width + 40), ControlPanels::header + 118 + 20 + static_cast<int>(banks.size()) * bank_height +
                                             (key ? KeyPanel::height + key_gap : 0) + (notes ? NotesPanel::height + key_gap : 0) + (pickers.empty() ? 0 : audio_height() + key_gap));
    }
    int audio_height() const { return ControlPanels::header + 10 + static_cast<int>(pickers.size()) * (AudioPicker::height + 6); }
    static constexpr int cell = 84, bank_height = 118, key_gap = 8;
    static int span(const Field& field) { return field.descriptor.kind == ParameterKind::choice ? 130 : cell; }
    Theme& theme;
    const InstrumentProvider& provider;
    Write write;
    int drags{};
    ControlPanels panels;
    std::vector<std::unique_ptr<Field>> fields;
    std::vector<Bank> banks;
    std::unique_ptr<KeyPanel> key;
    std::unique_ptr<NotesPanel> notes;
    std::vector<std::unique_ptr<AudioPicker>> pickers;
    std::unique_ptr<DevicePanel> panel; // Shows the controls of `fields`, `key`, `notes` and `pickers`, so it goes before them.
};

} // namespace kj::ui
