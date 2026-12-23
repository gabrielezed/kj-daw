#pragma once

#include "../components/TimeGrid.hpp"
#include "../components/RestartSwitch.hpp"
#include "../transport/DeviceHosting.hpp"
#include "../core/WorkspaceState.hpp"
#include "SourceMarkers.hpp"

#include <numeric>

namespace kj::ui {

// Backdrop for grouped device controls: one titled panel per parameter group.
class ControlPanels final : public juce::Component {
public:
    struct Panel { juce::Rectangle<int> bounds; juce::String name; };
    static constexpr int header = 26;

    explicit ControlPanels(Theme& appearance) : theme(appearance) {}

    void paint(juce::Graphics& g) override {
        for (const auto& panel : panels) {
            const auto area = panel.bounds.toFloat();
            g.setColour(theme.colors.alternate);
            g.fillRoundedRectangle(area, 4.0f);
            g.setColour(theme.colors.line);
            g.drawRoundedRectangle(area.reduced(0.5f), 4.0f, 1.0f);
            // A title tab with a slanted edge, as on hardware-style plug-in panels.
            const auto width = static_cast<float>(juce::GlyphArrangement::getStringWidthInt(font(13, true), panel.name)) + 28.0f;
            juce::Path tab;
            tab.startNewSubPath(area.getX(), area.getY() + header);
            tab.lineTo(area.getX(), area.getY() + 4.0f);
            tab.quadraticTo(area.getX(), area.getY(), area.getX() + 4.0f, area.getY());
            tab.lineTo(area.getX() + width, area.getY());
            tab.lineTo(area.getX() + width + 12.0f, area.getY() + header);
            tab.closeSubPath();
            g.setColour(theme.colors.panel.interpolatedWith(theme.colors.ink, 0.08f));
            g.fillPath(tab);
            g.setColour(theme.colors.accent);
            g.fillRect(area.getX() + 1.0f, area.getY() + header - 2.0f, width + 10.0f, 2.0f);
            text(g, panel.name, panel.bounds.withHeight(header).withTrimmedLeft(10), theme.colors.ink, 13, true);
        }
    }

    std::vector<Panel> panels;

private:
    Theme& theme;
};

// MIDI note name with middle C (60) as C4.
inline juce::String note_name(int note) {
    static constexpr std::array names{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return juce::String(names[static_cast<std::size_t>(note % 12)]) + juce::String(note / 12 - 1);
}

// A round LED switch for on/off parameters.
class LedToggle final : public juce::ToggleButton {
public:
    explicit LedToggle(Theme& appearance) : theme(appearance) { setWantsKeyboardFocus(true); }

    void paintButton(juce::Graphics& g, bool hover, bool) override {
        const auto led = juce::Rectangle<float>(22.0f, 22.0f).withCentre({getWidth() / 2.0f, 26.0f});
        g.setColour(theme.colors.backdrop);
        g.fillEllipse(led.expanded(2.5f));
        if (getToggleState()) {
            g.setColour(theme.colors.accent.withAlpha(0.22f));
            g.fillEllipse(led.expanded(6.0f));
            g.setGradientFill(juce::ColourGradient(theme.colors.accent.brighter(0.6f), led.getCentreX() - 3, led.getCentreY() - 4,
                                                   theme.colors.accent.darker(0.3f), led.getRight(), led.getBottom(), true));
        } else {
            const auto face = theme.colors.panel.interpolatedWith(theme.colors.ink, hover ? 0.2f : 0.1f);
            g.setGradientFill(juce::ColourGradient(face.brighter(0.15f), led.getCentreX(), led.getY(),
                                                   face.darker(0.25f), led.getCentreX(), led.getBottom(), false));
        }
        g.fillEllipse(led);
        g.setColour(hasKeyboardFocus(false) ? theme.colors.focus : theme.colors.line);
        g.drawEllipse(led, 1.0f);
        ui::text(g, getToggleState() ? "On" : "Off", {0, 44, getWidth(), 18}, theme.colors.muted, 11, false,
             juce::Justification::centred);
    }

private:
    Theme& theme;
};

class InstrumentEditor final : public juce::Component {
public:
    InstrumentEditor(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("Track instrument");
        addChildComponent(restart_button);
        restart_button.setTitle("Restart instrument");
        restart_button.onClick = [this] {
            const auto record = fault;
            if (record && record->restartable && restart) restart(*record);
        };
        addAndMakeVisible(type);
        addAndMakeVisible(scroll);
        addAndMakeVisible(reset);
        addAndMakeVisible(preview);
        scroll.setViewedComponent(&rows, false);
        scroll.setScrollBarsShown(true, false);
        type.setTitle("Instrument type");
        addAndMakeVisible(original);
        addChildComponent(editor_status);
        editor_status.onClick = [this] { if (open_original) open_original(track); };
        original.onClick = [this] { if (open_original) open_original(track); };
        type.onChange = [this] {
            if (type.getSelectedId() == audio_only_item) {
                apply(RemoveInstrument{track});
                return;
            }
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

    void refresh_host(std::span<const HostingRecord> records) {
        editor_status.update(state.editors(), track.value, 0);
        original.setVisible(original_available && !editor_status.isVisible());
        const auto item = std::ranges::find_if(records, [&](const auto& entry) {
            return entry.channel == track.value && !entry.slot.value && *entry.reason;
        });
        if (item == records.end()) {
            if (!fault) return;
            fault.reset();
            restart_button.setVisible(false);
        } else {
            fault = *item;
            restart_button.setVisible(true);
            restart_button.setEnabled(item->restartable);
            restart_button.setButtonText(std::string_view(item->state) == "restarting" ? "Restarting" : "Restart");
            restart_button.setTooltip(juce::String(item->reason) + ". Restart from the last committed settings.");
        }
        repaint(0, 0, getWidth(), 42);
    }

    void show(TrackId id) {
        refresh_host({});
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
            item_count = 0;
            type.addItem("None (audio only)", audio_only_item);
            type.addSeparator();
            for (const auto* entry : available)
                type.addItem(juce::String(std::string(entry->name)), ++item_count);
            if (!offered.empty()) type.addSectionHeading("Plug-ins, load when chosen");
            for (const auto& offer : offered)
                type.addItem(juce::String(offer.name), ++item_count);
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
        type.setEnabled(found != tracks.end());
        if (found != tracks.end() && audio_only(found->instrument)) {
            type.setSelectedId(audio_only_item, juce::dontSendNotification);
        } else if (provider) {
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
        original_available = provider && has_original && has_original(provider);
        editor_status.update(state.editors(), track.value, 0);
        original.setVisible(original_available && !editor_status.isVisible());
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
        // Wide enough for every panel on one row, up to the editor width; waveforms take the full width.
        std::vector<juce::String> groups;
        int natural = 0;
        for (const auto& field : fields) {
            if (std::ranges::find(groups, field->group) == groups.end()) {
                groups.push_back(field->group);
                natural += 16 + (groups.size() > 1 ? gap : 0);
            }
            natural += (field->descriptor.kind == ParameterKind::choice ? 2 : 1) * cell_width;
        }
        const auto width = has_markers() ? editor_width : std::clamp(natural + 24 + 12, 360, editor_width);
        const auto minimum = has_markers() ? 340 : 240;
        setSize(width, std::clamp(layout(width - 24 - 12, false) + chrome_height, minimum, std::max(minimum, max_height)));
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(12);
        restart_button.setBounds(bounds.removeFromTop(30).removeFromRight(108).withHeight(25));
        type.setBounds(bounds.removeFromTop(28));
        bounds.removeFromTop(6);
        auto footer = bounds.removeFromBottom(28);
        preview.setBounds(footer.removeFromRight(92));
        reset.setBounds(footer.removeFromLeft(reset.isVisible() ? 112 : 0));
        original.setBounds(footer.removeFromLeft(140));
        editor_status.setBounds(original.getBounds());
        bounds.removeFromBottom(4);
        scroll.setBounds(bounds);
        auto width = bounds.getWidth();
        if (layout(width, false) > bounds.getHeight()) width -= scroll.getScrollBarThickness() + 2;
        rows.setSize(width, layout(width, true));
        rows.repaint();
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, fault ? juce::String(fault->reason) : title, {12, 0, getWidth() - (fault ? 138 : 24), 38},
             fault ? theme.colors.danger : theme.colors.ink, 14, true);
    }

    std::function<bool(const InstrumentProvider*)> has_original;
    std::function<void(TrackId)> open_original;
    std::function<void(TrackId)> audition;
    std::function<void(const HostingRecord&)> restart;
    std::function<void(const juce::String&)> report;

private:
    std::optional<HostingRecord> fault;
    RestartSwitch restart_button;
    EditorSwitch editor_status;
    bool original_available{};
    juce::TextButton original{"Open plugin editor"};
    struct Gesture { TrackId target; Revision base; std::uint64_t generation; };
    struct Field {
        explicit Field(const ParameterDescriptor& metadata) : descriptor(metadata) {}
        const ParameterDescriptor& descriptor;
        juce::Label label;
        juce::String group;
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
    static constexpr int row_height = 30, marker_height = 176, cell_width = 76, cell_height = 98, gap = 8,
                         editor_width = 780, chrome_height = 124;
    // Instruments and offers use IDs 1..N in list order; the audio-only choice sits outside that range.
    static constexpr int audio_only_item = 1 << 20;
    int item_count{};
    WorkspaceState& state;
    Theme& theme;
    TrackId track{};
    juce::String title;
    juce::ComboBox type;
    juce::TextButton reset{"Reset Defaults"}, preview{"Audition"};
    ControlPanels rows{theme};
    juce::Viewport scroll;
    const InstrumentProvider* showing{};
    std::vector<const InstrumentProvider*> available;
    std::vector<DeviceOffer> offered;
    std::vector<std::unique_ptr<Field>> fields;
    std::vector<std::unique_ptr<BindingField>> bindings;
    std::shared_ptr<const Project> bound_project;

    // Places binding rows, waveforms and grouped control panels; returns the content height.
    // Panels flow left to right, wrap to the width and stretch to fill each row.
    int layout(int width, bool place) {
        int y = 0;
        for (auto& field : bindings) {
            if (place) {
                auto row = juce::Rectangle<int>(0, y, width, row_height).reduced(0, 3);
                field->label.setBounds(row.removeFromLeft(82));
                field->control.setBounds(row);
            }
            y += row_height;
            if (field->markers) {
                if (place) field->markers->setBounds(0, y + 2, width, marker_height - 6);
                y += marker_height;
            }
        }
        if (place) rows.panels.clear();
        struct Plan { juce::String name; std::vector<std::vector<Field*>> lines; int width{}, height{}; };
        std::vector<Plan> plans;
        const auto span = [](const Field& field) { return field.descriptor.kind == ParameterKind::choice ? 2 : 1; };
        const auto inner = std::max(cell_width * 2, width - 16);
        for (auto& owned : fields) {
            auto* field = owned.get();
            auto found = std::ranges::find(plans, field->group, &Plan::name);
            if (found == plans.end()) found = plans.insert(plans.end(), Plan{field->group, {{}}});
            const auto used = std::accumulate(found->lines.back().begin(), found->lines.back().end(), 0,
                [&](int total, const Field* f) { return total + span(*f) * cell_width; });
            if (used + span(*field) * cell_width > inner && !found->lines.back().empty()) found->lines.emplace_back();
            found->lines.back().push_back(field);
        }
        for (auto& plan : plans) {
            for (const auto& line : plan.lines)
                plan.width = std::max(plan.width, 16 + std::accumulate(line.begin(), line.end(), 0,
                    [&](int total, const Field* f) { return total + span(*f) * cell_width; }));
            plan.height = ControlPanels::header + static_cast<int>(plan.lines.size()) * cell_height + 6;
        }
        if (!plans.empty() && y > 0) y += gap;
        for (std::size_t first = 0; first < plans.size();) {
            auto last = first + 1;
            auto used = plans[first].width;
            while (last < plans.size() && used + gap + plans[last].width <= width) used += gap + plans[last++].width;
            const auto count = static_cast<int>(last - first);
            const auto extra = std::max(0, width - used) / count;
            int x = 0, height = 0;
            for (auto i = first; i < last; ++i) {
                auto& plan = plans[i];
                const auto panel_width = i + 1 == last ? width - x : plan.width + extra;
                height = std::max(height, plan.height);
                if (place) {
                    rows.panels.push_back({{x, y, panel_width, plan.height}, plan.name});
                    auto line_y = y + ControlPanels::header + 2;
                    for (const auto& line : plan.lines) {
                        const auto line_width = std::accumulate(line.begin(), line.end(), 0,
                            [&](int total, const Field* f) { return total + span(*f) * cell_width; });
                        auto cx = x + (panel_width - line_width) / 2;
                        for (auto* field : line) {
                            const juce::Rectangle<int> cell(cx, line_y, span(*field) * cell_width, cell_height);
                            if (field->descriptor.kind == ParameterKind::choice)
                                field->control->setBounds(cell.withSizeKeepingCentre(cell.getWidth() - 10, 26).translated(0, -8));
                            else
                                field->control->setBounds(cell.withHeight(70).reduced(2, 0));
                            field->label.setBounds(cell.withTop(cell.getY() + 70).withHeight(28).reduced(1, 0));
                            cx += cell.getWidth();
                        }
                        line_y += cell_height;
                    }
                }
                x += panel_width + gap;
            }
            y += height + gap;
            first = last;
        }
        return y;
    }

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
        field.label.setJustificationType(juce::Justification::centredTop);
        field.label.setFont(font(11.5f));
        field.label.setMinimumHorizontalScale(0.8f);
        field.label.setBorderSize({});
        field.label.setColour(juce::Label::textColourId, theme.colors.muted);
        field.group = descriptor.group.empty() ? juce::String(std::string(showing->name)) :
            juce::String(std::string(descriptor.group));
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
            auto button = std::make_unique<LedToggle>(theme);
            auto* control = button.get();
            control->onClick = [control, write] { write(control->getToggleState()); };
            field.update = [control](const ParameterValue& value) {
                control->setToggleState(std::get<bool>(value), juce::dontSendNotification);
            };
            field.control = std::move(button);
        } else {
            auto slider = std::make_unique<juce::Slider>(juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow);
            auto* control = slider.get();
            const bool integral = descriptor.kind == ParameterKind::integer;
            control->setWantsKeyboardFocus(true);
            control->setRange(descriptor.minimum, descriptor.maximum, descriptor.step);
            control->setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
            // A full turn of the mouse covers the range; Ctrl+drag (or Cmd on macOS) moves finely.
            control->setMouseDragSensitivity(240);
            control->setVelocityBasedMode(false);
            control->setVelocityModeParameters(0.4, 1, 0.02, true, juce::ModifierKeys::ctrlModifier);
            control->setNumDecimalPlacesToDisplay(integral ? 0 : descriptor.step < 0.01 ? 2 : 1);
            if (descriptor.unit == "note") {
                // MIDI note values read as names, with middle C (60) as C4.
                control->textFromValueFunction = [](double value) {
                    const auto note = juce::roundToInt(value);
                    return note_name(note) + " (" + juce::String(note) + ")";
                };
                control->valueFromTextFunction = [](const juce::String& entry) {
                    const auto trimmed = entry.trim();
                    if (trimmed.containsOnly("0123456789")) return trimmed.getDoubleValue();
                    for (int note = 0; note < 128; ++note)
                        if (trimmed.upToFirstOccurrenceOf(" ", false, false)
                                .equalsIgnoreCase(note_name(note)))
                            return double(note);
                    return 60.0;
                };
            } else if (!descriptor.unit.empty()) {
                control->setTextValueSuffix(" " + juce::String(std::string(descriptor.unit)));
            }
            control->setTextBoxStyle(juce::Slider::TextBoxBelow, false, cell_width - 8, 18);
            control->setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
            control->setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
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
