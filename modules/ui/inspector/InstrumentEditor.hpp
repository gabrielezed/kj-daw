#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include "SourceMarkers.hpp"

namespace kj::ui {

class InstrumentEditor final : public juce::Component {
public:
    InstrumentEditor(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("Track instrument");
        addAndMakeVisible(type);
        addAndMakeVisible(scroll);
        addAndMakeVisible(reset);
        addAndMakeVisible(preview);
        scroll.setViewedComponent(&rows, false);
        scroll.setScrollBarsShown(true, false);
        type.setTitle("Instrument type");
        addAndMakeVisible(original);
        original.onClick = [this] { if (open_original) open_original(track); };
        type.onChange = [this] {
            const auto id = static_cast<std::size_t>(type.getSelectedId());
            if (id == 0 || id > available.size() + offered.size()) return;
            auto chosen = id <= available.size() ? std::string(available[id - 1]->id) : offered[id - available.size() - 1].type;
            // A discovered plug-in loads on first use.
            try { state.offers.ensure(state.devices, chosen); }
            catch (const std::exception& e) { if (report) report(e.what()); refresh(); return; }
            apply(AssignInstrument{track, std::move(chosen)});
        };
        reset.onClick = [this] { apply(ResetDeviceParameters{track}); };
        preview.onClick = [this] { if (audition) audition(track); };
    }

    void show(TrackId id) {
        track = id;
        refresh();
    }

    void refresh() {
        const auto instruments = state.devices.instruments();
        auto pending = state.offers.pending(state.devices, true);
        if (instruments != available || !std::ranges::equal(pending, offered, {}, &DeviceOffer::type, &DeviceOffer::type)) {
            available = instruments;
            offered = std::move(pending);
            type.clear(juce::dontSendNotification);
            for (const auto* entry : available)
                type.addItem(juce::String(std::string(entry->name)), type.getNumItems() + 1);
            if (!offered.empty()) type.addSectionHeading("Plug-ins, load when chosen");
            for (const auto& offer : offered)
                type.addItem(juce::String(offer.name), type.getNumItems() + 1);
        }
        const auto& tracks = state.view.project->tracks;
        const auto found = std::ranges::find(tracks, track, &Track::id);
        title = found != tracks.end() ? juce::String(found->name) : "Track unavailable";
        const InstrumentProvider* provider = nullptr;
        DeviceState effective;
        if (found != tracks.end()) {
            provider = state.devices.resolve(found->instrument);
            if (provider) {
                try { effective = state.devices.effective(found->instrument); }
                catch (const Error&) { provider = nullptr; }
            }
        }
        type.setEnabled(found != tracks.end() && (!available.empty() || !offered.empty()));
        if (provider) {
            const auto selected = std::ranges::find(available, provider);
            type.setSelectedId(static_cast<int>(selected - available.begin()) + 1, juce::dontSendNotification);
        } else {
            type.setSelectedId(0, juce::dontSendNotification);
            if (found != tracks.end())
                type.setText(found->instrument.type.empty() ? "No instrument available" :
                    "Unavailable: " + juce::String(found->instrument.type), juce::dontSendNotification);
        }
        if (provider != showing) {
            rebuild(provider);
            fit();
        }
        bool playable = provider != nullptr;
        if (bound_project != state.view.project) {
            const auto prior = std::exchange(bound_project, state.view.project);
            if (!prior || !std::ranges::equal(prior->assets, bound_project->assets, [](const AudioAsset& a, const AudioAsset& b) {
                    return a.id == b.id && a.name == b.name && a.availability() == b.availability();
                })) {
                for (auto& field : bindings) update_assets(*field);
            }
        }
        for (auto& field : bindings) {
            const auto id = bound_audio_asset(effective, field->descriptor.id);
            const auto it = std::ranges::find(field->choices, id);
            field->control.setSelectedId(it == field->choices.end() ? 1 :
                static_cast<int>(it - field->choices.begin()) + 2, juce::dontSendNotification);
            const auto* asset = find_asset(*state.view.project, id);
            if ((field->descriptor.required || id.value != 0) && (!asset || !asset->content))
                playable = false;
            if (field->markers) {
                std::vector<SourceMarkers::Marker> markers;
                for (const auto& descriptor : provider->parameters)
                    if (descriptor.binding == field->descriptor.id)
                        if (const auto* value = device_value(effective, descriptor.id))
                            markers.push_back({&descriptor, std::visit([](auto item) { return double(item); }, *value)});
                field->markers->show(asset ? asset->content : nullptr, std::move(markers));
            }
        }
        preview.setEnabled(playable);
        reset.setVisible(provider && !provider->sparse_parameters && !provider->parameters.empty());
        original.setVisible(provider && has_original && has_original(provider));
        for (auto& field : fields) {
            if (const auto* value = device_value(effective, field->descriptor.id)) field->update(*value);
        }
        resized();
        repaint();
    }

    bool has_markers() const {
        return std::ranges::any_of(bindings, [](const auto& field) { return field->markers != nullptr; });
    }

    // The tallest the editor may grow; set by the host before showing it.
    int max_height{340};

    void fit() {
        setSize(has_markers() ? 560 : 360, std::clamp(content_height() + 112, 340, std::max(340, max_height)));
    }

    int content_height() const {
        auto height = static_cast<int>(fields.size() + bindings.size()) * row_height;
        for (const auto& field : bindings) if (field->markers) height += marker_height;
        return height;
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(12);
        bounds.removeFromTop(30);
        type.setBounds(bounds.removeFromTop(28));
        bounds.removeFromTop(6);
        auto footer = bounds.removeFromBottom(28);
        preview.setBounds(footer.removeFromRight(92));
        reset.setBounds(footer.removeFromLeft(reset.isVisible() ? 112 : 0));
        original.setBounds(footer.removeFromLeft(140));
        bounds.removeFromBottom(4);
        scroll.setBounds(bounds);
        const auto height = content_height();
        const auto width = std::max(0, bounds.getWidth() - (height > bounds.getHeight() ? scroll.getScrollBarThickness() : 0));
        rows.setSize(width, height);
        auto area = rows.getLocalBounds();
        for (auto& field : bindings) {
            auto row = area.removeFromTop(row_height).reduced(0, 3);
            field->label.setBounds(row.removeFromLeft(getWidth() >= 500 ? 140 : 82));
            field->control.setBounds(row);
            if (field->markers) field->markers->setBounds(area.removeFromTop(marker_height).reduced(0, 3));
        }
        for (auto& field : fields) {
            auto row = area.removeFromTop(row_height).reduced(0, 3);
            const bool wide = getWidth() >= 500;
            if (field->descriptor.kind == ParameterKind::choice || wide) field->label.setBounds(row.removeFromLeft(wide ? 140 : 118));
            else field->label.setBounds(row.removeFromLeft(82));
            field->control->setBounds(row);
        }
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, title, {12, 0, getWidth() - 24, 38}, theme.colors.ink, 14, true);
    }

    std::function<bool(const InstrumentProvider*)> has_original;
    std::function<void(TrackId)> open_original;
    std::function<void(TrackId)> audition;
    std::function<void(const juce::String&)> report;

private:
    juce::TextButton original{"Open plugin editor"};
    struct Gesture { TrackId target; Revision base; std::uint64_t generation; };
    struct Field {
        explicit Field(const ParameterDescriptor& metadata) : descriptor(metadata) {}
        const ParameterDescriptor& descriptor;
        juce::Label label;
        std::unique_ptr<juce::Component> control;
        std::function<void(const ParameterValue&)> update;
        std::optional<Gesture> gesture;
    };
    struct BindingField {
        explicit BindingField(const AudioBindingDescriptor& metadata) : descriptor(metadata) {}
        const AudioBindingDescriptor& descriptor;
        juce::Label label;
        juce::ComboBox control;
        std::vector<AudioAssetId> choices;
        std::unique_ptr<SourceMarkers> markers;
        std::optional<Gesture> gesture;
    };
    static constexpr int row_height = 30, marker_height = 132;
    WorkspaceState& state;
    Theme& theme;
    TrackId track{};
    juce::String title;
    juce::ComboBox type;
    juce::TextButton reset{"Reset Defaults"}, preview{"Audition"};
    juce::Component rows;
    juce::Viewport scroll;
    const InstrumentProvider* showing{};
    std::vector<const InstrumentProvider*> available;
    std::vector<DeviceOffer> offered;
    std::vector<std::unique_ptr<Field>> fields;
    std::vector<std::unique_ptr<BindingField>> bindings;
    std::shared_ptr<const Project> bound_project;

    void rebuild(const InstrumentProvider* provider) {
        fields.clear();
        bindings.clear();
        bound_project.reset();
        showing = provider;
        scroll.setViewPosition(0, 0);
        if (!provider) return;
        for (const auto& descriptor : provider->audio_bindings) {
            auto& field = *bindings.emplace_back(std::make_unique<BindingField>(descriptor));
            const auto label = juce::String(std::string(descriptor.label));
            field.label.setText(label, juce::dontSendNotification);
            field.control.setTitle(label);
            field.control.onChange = [this, &field] {
                const auto choice = field.control.getSelectedId();
                if (choice > 0) apply(BindDeviceAudio{track, std::string(field.descriptor.id),
                    choice == 1 ? AudioAssetId{} : field.choices[static_cast<std::size_t>(choice - 2)]});
            };
            rows.addAndMakeVisible(field.label);
            rows.addAndMakeVisible(field.control);
            if (std::ranges::any_of(provider->parameters, [&](const auto& p) { return p.binding == descriptor.id; })) {
                field.markers = std::make_unique<SourceMarkers>(theme);
                field.markers->setTitle(label + " markers");
                field.markers->on_drag_start = [this, &field] {
                    field.gesture = Gesture{track, state.view.revision, state.generation};
                };
                field.markers->on_commit = [this, &field, type_id = std::string(provider->id)]
                                           (const ParameterDescriptor& parameter, double value) {
                    const auto gesture = std::exchange(field.gesture, std::nullopt);
                    if (!gesture || gesture->generation != state.generation) { refresh(); return; }
                    const ParameterValue typed = parameter.kind == ParameterKind::integer ?
                        ParameterValue(static_cast<std::int32_t>(value)) : ParameterValue(value);
                    const std::array<Command, 1> commands{SetDeviceParameter{gesture->target,
                        std::string(parameter.id), typed, type_id}};
                    commit(commands, gesture->base);
                };
                rows.addAndMakeVisible(*field.markers);
            }
        }
        if (!provider->sparse_parameters)
            for (const auto& descriptor : provider->parameters) add_field(descriptor, provider->id);
    }

    void update_assets(BindingField& field) {
        field.choices.clear();
        field.control.clear(juce::dontSendNotification);
        field.control.addItem(field.descriptor.required ? "Choose an audio asset..." : "Unassigned", 1);
        for (const auto& asset : state.view.project->assets) {
            if (asset.metadata.channels > field.descriptor.max_channels) continue;
            field.choices.push_back(asset.id);
            auto label = juce::String(asset.name);
            if (!asset.content) label += " (Unavailable)";
            field.control.addItem(label, static_cast<int>(field.choices.size()) + 1);
        }
    }

    void add_field(const ParameterDescriptor& descriptor, std::string_view type_id) {
        auto& field = *fields.emplace_back(std::make_unique<Field>(descriptor));
        const auto label = juce::String(std::string(descriptor.label));
        field.label.setText(label, juce::dontSendNotification);
        const auto write = [this, parameter = std::string(descriptor.id), expected = std::string(type_id)]
                           (ParameterValue value, std::optional<Gesture> gesture = {}) {
            if (gesture && gesture->generation != state.generation) return;
            const std::array<Command, 1> commands{SetDeviceParameter{gesture ? gesture->target : track,
                parameter, value, expected}};
            commit(commands, gesture ? gesture->base : state.view.revision);
        };
        if (descriptor.kind == ParameterKind::choice) {
            auto box = std::make_unique<juce::ComboBox>();
            auto* control = box.get();
            const auto choices = descriptor.choices;
            for (std::size_t i = 0; i < choices.size(); ++i)
                control->addItem(juce::String(std::string(choices[i].label)), static_cast<int>(i + 1));
            control->onChange = [control, choices, write] {
                if (const auto id = control->getSelectedId()) write(choices[static_cast<std::size_t>(id - 1)].value);
            };
            field.update = [control, choices](const ParameterValue& value) {
                const auto chosen = std::ranges::find(choices, std::get<std::int32_t>(value), &ParameterChoice::value);
                control->setSelectedId(chosen == choices.end() ? 0 : static_cast<int>(chosen - choices.begin()) + 1,
                                       juce::dontSendNotification);
            };
            field.control = std::move(box);
        } else if (descriptor.kind == ParameterKind::boolean) {
            auto button = std::make_unique<juce::ToggleButton>();
            auto* control = button.get();
            control->onClick = [control, write] { write(control->getToggleState()); };
            field.update = [control](const ParameterValue& value) {
                control->setToggleState(std::get<bool>(value), juce::dontSendNotification);
            };
            field.control = std::move(button);
        } else {
            auto slider = std::make_unique<juce::Slider>(juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight);
            auto* control = slider.get();
            const bool integral = descriptor.kind == ParameterKind::integer;
            control->setWantsKeyboardFocus(true);
            control->setRange(descriptor.minimum, descriptor.maximum, descriptor.step);
            if (!descriptor.unit.empty()) control->setTextValueSuffix(" " + juce::String(std::string(descriptor.unit)));
            control->setTextBoxStyle(juce::Slider::TextBoxRight, false, 104, 24);
            control->setDoubleClickReturnValue(true, std::visit([](auto value) { return double(value); }, descriptor.initial));
            control->onDragStart = [this, &field] { field.gesture = Gesture{track, state.view.revision, state.generation}; };
            const auto value = [control, integral]() -> ParameterValue {
                if (integral) return static_cast<std::int32_t>(control->getValue());
                return control->getValue();
            };
            control->onValueChange = [&field, write, value] { if (!field.gesture) write(value()); };
            control->onDragEnd = [&field, write, value] {
                if (const auto gesture = std::exchange(field.gesture, std::nullopt)) write(value(), gesture);
            };
            field.update = [control, &field](const ParameterValue& current) {
                if (!field.gesture)
                    control->setValue(std::visit([](auto item) { return double(item); }, current), juce::dontSendNotification);
            };
            field.control = std::move(slider);
        }
        field.control->setTitle(label);
        rows.addAndMakeVisible(field.label);
        rows.addAndMakeVisible(*field.control);
        field.control->sendLookAndFeelChange();
    }

    void apply(Command command) {
        const std::array commands{std::move(command)};
        commit(commands, state.view.revision);
    }

    void commit(std::span<const Command> commands, Revision base) {
        try { state.commit(commands, base); }
        catch (const std::exception& e) { if (report) report(e.what()); }
        refresh();
    }
};

} // namespace kj::ui
