#pragma once

#include "../components/TimeGrid.hpp"
#include "../components/PresetButton.hpp"
#include "../components/RestartSwitch.hpp"
#include "../components/SoundChoice.hpp"
#include "../components/TagButton.hpp"
#include "../core/Text.hpp"
#include "../transport/DeviceHosting.hpp"
#include "../core/WorkspaceState.hpp"
#include "BindAudio.hpp"
#include "DeviceControl.hpp"
#include "DevicePanel.hpp"
#include "SourceAnalysis.hpp"

#include <kj/fit.hpp>

#include <numeric>

namespace kj::ui {

class InstrumentEditor final : public juce::Component {
public:
    InstrumentEditor(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("Track Instrument");
        tools.arrange = [this] { arrange_tools(); };
        tools.addChildComponent(restart_button);
        restart_button.setTitle("Restart instrument");
        restart_button.onClick = [this] {
            const auto record = fault;
            if (record && record->restartable && restart) restart(*record);
        };
        tools.addChildComponent(tag);
        tag.onClick = [this] {
            const auto& tracks = state.view.project->tracks;
            const auto found = std::ranges::find(tracks, track, &Track::id);
            if (found == tracks.end()) return;
            ask_label(*this, theme, state, found->instrument_tags, SetDeviceLabel{track, {}}, [this](Command command, Revision) { apply(std::move(command)); }, report);
        };
        addAndMakeVisible(output_port);
        output_port.setTitle("MIDI output");
        addChildComponent(output_channel);
        output_channel.setTitle("Output channel");
        for (int i = 1; i <= 16; ++i) output_channel.addItem("Out " + juce::String(i), i);
        const auto commit_route = [this] {
            const auto index = static_cast<std::size_t>(output_port.getSelectedId());
            if (!index || index > destinations.size()) return;
            auto next = destinations[index-1];
            if (!next.device.empty()) {
                next.channel = static_cast<unsigned>(std::max(1, output_channel.getSelectedId()));
                next.msb = static_cast<unsigned>(patch[0].getSelectedId()-1);
                next.lsb = static_cast<unsigned>(patch[1].getSelectedId()-1);
                next.program = static_cast<unsigned>(patch[2].getSelectedId()-1);
            }
            apply(SetMidiOutput{track, std::move(next)});
        };
        output_port.onChange = output_channel.onChange = commit_route;
        for (std::size_t i = 0; i < patch.size(); ++i) {
            auto& box = patch[i];
            addChildComponent(box);
            const juce::String label = i == 0 ? "MSB " : i == 1 ? "LSB " : "Prog ";
            box.setTitle(label + "(0-127)");
            box.addItem(label + "Off", 129);
            for (int n = 0; n < 128; ++n) box.addItem(label + juce::String(n), n+1);
            box.onChange = commit_route;
        }
        addAndMakeVisible(midi_port);
        addAndMakeVisible(midi_channel);
        midi_port.setTitle("MIDI input");
        midi_channel.setTitle("MIDI channel");
        midi_channel.addItem("All channels", 1);
        for (int i = 1; i <= 16; ++i) midi_channel.addItem("Channel " + juce::String(i), i+1);
        midi_port.onChange = midi_channel.onChange = [this] {
            const auto index = static_cast<std::size_t>(midi_port.getSelectedId());
            if (!index || index > routes.size() || !midi_channel.getSelectedId()) return;
            auto next = routes[index-1];
            next.channel = static_cast<unsigned>(midi_channel.getSelectedId()-1);
            apply(SetMidiInput{track, std::move(next)});
        };
        addAndMakeVisible(type);
        addAndMakeVisible(scroll);
        addAndMakeVisible(reset);
        addAndMakeVisible(preview);
        addAndMakeVisible(presets);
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
            catch (const std::exception& e) { if (report) report(error_text(e)); refresh(); return; }
            apply(AssignInstrument{track, std::move(chosen)});
        };
        reset.onClick = [this] { apply(ResetDeviceParameters{track}); };
        presets.target = [this] { return std::optional(PresetButton::Target{track.value, {}}); };
        presets.apply = [this](Command command) { apply(std::move(command)); };
        presets.report = [this](const juce::String& text) { if (report) report(text); };
        presets.done = [this](const juce::String& text) { if (notify) notify(text); };
        preview.onClick = [this] { if (audition) audition(track); };
    }

    void refresh_midi() {
        const auto& tracks = state.view.project->tracks;
        const auto found = std::ranges::find(tracks, track, &Track::id);
        if (found != tracks.end()) {
            auto ports = midi_outputs ? midi_outputs() : std::vector<MidiOutputRoute>{};
            const auto& out = found->midi_output;
            if (shown_output != out || output_list != ports) {
                shown_output = out;
                output_list = ports;
                destinations = std::move(ports);
                destinations.insert(destinations.begin(), MidiOutputRoute{});
                output_port.clear(juce::dontSendNotification);
                output_port.addItem("No MIDI output", 1);
                for (std::size_t i = 1; i < destinations.size(); ++i)
                    output_port.addItem(juce::String(destinations[i].name), static_cast<int>(i+1));
                const auto choice = std::ranges::find(destinations, out.device, &MidiOutputRoute::device);
                const auto index = static_cast<int>(choice - destinations.begin()) + 1;
                if (choice == destinations.end()) {
                    destinations.push_back(out);
                    output_port.addItem(juce::String(out.name) + " (missing)", index);
                }
                output_port.setSelectedId(index, juce::dontSendNotification);
                output_channel.setSelectedId(static_cast<int>(out.channel), juce::dontSendNotification);
                output_channel.setVisible(index > 1);
                for (auto& box : patch) box.setVisible(index > 1);
                patch[0].setSelectedId(static_cast<int>(out.msb+1), juce::dontSendNotification);
                patch[1].setSelectedId(static_cast<int>(out.lsb+1), juce::dontSendNotification);
                patch[2].setSelectedId(static_cast<int>(out.program+1), juce::dontSendNotification);
            }
            auto available_inputs = midi_inputs ? midi_inputs() : std::vector<MidiRoute>{};
            if (shown_route == found->midi && port_list == available_inputs) return;
            shown_route = found->midi;
            port_list = available_inputs;
            routes = std::move(available_inputs);
            routes.insert(routes.begin(), MidiRoute{});
            const auto& route = found->midi;
            midi_port.clear(juce::dontSendNotification);
            midi_port.addItem("All MIDI inputs", 1);
            for (std::size_t i = 1; i < routes.size(); ++i)
                midi_port.addItem(juce::String(routes[i].name), static_cast<int>(i+1));
            const auto match = std::ranges::find(routes, route.input, &MidiRoute::input);
            const auto selected = static_cast<int>(match - routes.begin())+1;
            if (match == routes.end()) {
                routes.push_back(route);
                midi_port.addItem(juce::String(route.name) + " (missing)", selected);
            }
            midi_port.setSelectedId(selected, juce::dontSendNotification);
            midi_channel.setSelectedId(static_cast<int>(route.channel+1), juce::dontSendNotification);
        }
    }

    void refresh_host(std::span<const HostingRecord> records) {
        editor_status.update(state.editors(), track.value, 0);
        original.setVisible(original_available && !editor_status.isVisible());
        const auto item = std::ranges::find_if(records, [&](const auto& entry) {
            return entry.channel == track.value && !entry.slot.value && *entry.reason;
        });
        if (item == records.end()) {
            if (!fault) return announce();
            fault.reset();
            restart_button.setVisible(false);
        } else {
            fault = *item;
            restart_button.setVisible(true);
            restart_button.setEnabled(item->restartable);
            restart_button.setButtonText(std::string_view(item->state) == "restarting" ? "Restarting" : "Restart");
            restart_button.setTooltip(juce::String(item->reason) + ". Restart from the last committed settings.");
        }
        tag.setVisible(taggable && !fault);
        announce();
    }

    void show(TrackId id) {
        refresh_host({});
        if (track != id)
            for (auto& field : bindings)
                if (field->analysis) field->analysis->clear();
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
            const auto label = [](std::string_view name, std::string_view format) {
                auto text = juce::String(std::string(name));
                if (!format.empty()) text << "   /   " << juce::String(std::string(format));
                return text;
            };
            type.addItem("None (audio only)", audio_only_item);
            type.addSeparator();
            for (const auto* entry : available)
                type.addItem(label(entry->name, entry->format), ++item_count);
            if (!offered.empty()) type.addSectionHeading("Plug-ins, load when chosen");
            for (const auto& offer : offered)
                type.addItem(label(offer.name, offer.format), ++item_count);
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
        taggable = found != tracks.end() && !audio_only(found->instrument);
        tag.setVisible(taggable && !fault);
        tag.show(!taggable || found->instrument_tags.empty() ? TagText{} : TagText{found->instrument_tags, settings_mark(found->instrument)});
        refresh_midi();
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
                if (field->analysis) field->analysis->show(asset ? asset->content : nullptr, effective, asset ? sample_context(*asset) : SampleContext{});
            }
        }
        for (auto& offer : offers) offer->show(effective);
        preview.setEnabled(playable);
        presets.setEnabled(provider != nullptr);
        reset.setVisible(provider && !provider->sparse_parameters && !provider->parameters.empty());
        original_available = provider && has_original && has_original(provider);
        editor_status.update(state.editors(), track.value, 0);
        original.setVisible(original_available && !editor_status.isVisible());
        for (auto& field : fields) {
            if (const auto* value = device_value(effective, field->descriptor.id)) field->update(*value);
        }
        if (panel && provider) panel->show(effective);
        announce();
        resized();
        repaint();
    }

    TrackId shown() const noexcept { return track; }

    bool has_markers() const {
        return std::ranges::any_of(bindings, [](const auto& field) { return field->markers != nullptr; });
    }

    // The tallest the editor may grow; set by the host before showing it.
    int max_height{340}, max_width{editor_width};
    // Dedicated panels, registered at the composition root.
    const DevicePanels* panels{};

    void fit() {
        if (panel) {
            const auto bar = scroll.getScrollBarThickness() + 2;
            const auto width = std::min(panel->getWidth() + 24, max_width), height = panel->getHeight() + chrome_height;
            const bool narrow = width < panel->getWidth() + 24;
            const auto shown = std::min(height + (narrow ? bar : 0), max_height);
            setSize(shown < height && !narrow ? std::min(width + bar, max_width) : width, shown);
            return;
        }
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
        auto heading = bounds.removeFromTop(28);
        for (auto offer = offers.rbegin(); offer != offers.rend(); ++offer) {
            (*offer)->control->setBounds(heading.removeFromRight(offer_width));
            heading.removeFromRight(gap);
        }
        auto routing = bounds.removeFromTop(32).withTrimmedTop(4);
        midi_channel.setBounds(routing.removeFromRight(135));
        midi_port.setBounds(routing.withTrimmedRight(5));
        auto destination = bounds.removeFromTop(32).withTrimmedTop(4);
        output_channel.setBounds(destination.removeFromRight(100));
        output_port.setBounds(destination.withTrimmedRight(5));
        auto bank = bounds.removeFromTop(32).withTrimmedTop(4);
        const int third = bank.getWidth()/3;
        for (auto& box : patch) box.setBounds(bank.removeFromLeft(third).withTrimmedRight(3));
        type.setBounds(heading);
        bounds.removeFromTop(6);
        auto footer = bounds.removeFromBottom(28);
        preview.setBounds(footer.removeFromRight(92));
        presets.setBounds(footer.removeFromRight(92).withTrimmedRight(6));
        reset.setBounds(footer.removeFromLeft(reset.isVisible() ? 112 : 0));
        original.setBounds(footer.removeFromLeft(140));
        editor_status.setBounds(original.getBounds());
        bounds.removeFromBottom(4);
        scroll.setBounds(bounds);
        scroll.setScrollBarsShown(true, panel != nullptr);
        if (panel) {
            rows.panels.clear();
            rows.setSize(panel->getWidth(), panel->getHeight());
            panel->setTopLeftPosition(0, 0);
            return;
        }
        auto width = bounds.getWidth();
        if (layout(width, false) > bounds.getHeight()) width -= scroll.getScrollBarThickness() + 2;
        rows.setSize(width, layout(width, true));
        rows.repaint();
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
    }

    // The label and the Restart switch, for the title bar of the panel around the editor.
    juce::Component& title_tools() noexcept { return tools; }
    std::function<void(const juce::String& title, bool fault)> titled; // What that bar says.

    std::function<bool(const InstrumentProvider*)> has_original;
    std::function<void(TrackId)> open_original;
    std::function<std::vector<MidiOutputRoute>()> midi_outputs;
    std::function<std::vector<MidiRoute>()> midi_inputs;
    std::function<void(TrackId)> audition;
    std::function<void(TrackId, unsigned velocity)> play;
    std::function<void(const HostingRecord&)> restart;
    std::function<void(const juce::String&)> report;
    std::function<void(const juce::String&)> notify; // Good news, such as an exported preset.
    // Plays a value of an instrument that is edited in place while its knob moves. Null returns to the committed value.
    std::function<void(TrackId, std::string_view, const ParameterValue*)> hear;

    // A drag that ends without its mouse release, because the window closed, commits nothing.
    void abandon_drag() {
        bool abandoned = false;
        for (auto& field : fields) abandoned |= std::exchange(field->gesture, std::nullopt).has_value();
        if (abandoned && hear) hear(track, {}, nullptr);
    }

private:
    static constexpr int editor_width = 780;
    std::optional<HostingRecord> fault;
    RestartSwitch restart_button;
    EditorSwitch editor_status;
    bool original_available{};
    juce::TextButton original{"Open Plug-in Editor"};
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
        std::unique_ptr<SourceAnalysis> analysis;
        std::optional<Gesture> gesture;
    };
    // An operation that the provider offers to generic editors. One choice is a menu that runs it at once and shows the
    // choice that the current state equals. An operation without arguments is a button.
    struct Offer {
        explicit Offer(const DeviceOperation& declared) : operation(declared) {
            const auto label = juce::String(std::string(operation.label));
            if (operation.arguments.empty()) {
                auto button = std::make_unique<juce::TextButton>(label);
                button->onClick = [this] { run({}); };
                control = std::move(button);
            } else {
                auto box = std::make_unique<juce::ComboBox>();
                menu = box.get();
                add_choices(*menu->getRootMenu(), operation.arguments.front(), 1);
                menu->setTextWhenNothingSelected(label);
                menu->onChange = [this] {
                    if (const auto item = menu->getSelectedId()) run(arguments(static_cast<std::size_t>(item - 1)));
                };
                control = std::move(box);
            }
            control->setTitle(label);
            if (auto* tip = dynamic_cast<juce::SettableTooltipClient*>(control.get())) tip->setTooltip(juce::String(std::string(operation.description)));
        }
        std::vector<DeviceParameter> arguments(std::size_t choice) const {
            const auto& argument = operation.arguments.front();
            return {{std::string(argument.id), argument.choices[choice].value}};
        }
        void show(const DeviceState& state) {
            if (!menu || state == shown) return;
            shown = state;
            int match = 0;
            for (std::size_t i = 0; i < operation.arguments.front().choices.size() && !match; ++i) {
                const auto chosen = arguments(i);
                if (operation.mutate({state, {}, chosen}) == state) match = static_cast<int>(i) + 1;
            }
            menu->setSelectedId(match, juce::dontSendNotification);
        }
        const DeviceOperation& operation;
        std::unique_ptr<juce::Component> control;
        juce::ComboBox* menu{};
        DeviceState shown;
        std::function<void(std::vector<DeviceParameter>)> run;
    };
    static constexpr int offer_width = 190;
    static constexpr int row_height = 30, marker_height = 176, cell_width = 76, cell_height = 98, gap = 8, chrome_height = 186;
    // Instruments and offers use IDs 1..N in list order; the audio-only choice sits outside that range.
    static constexpr int audio_only_item = 1 << 20;
    int item_count{};
    WorkspaceState& state;
    Theme& theme;
    TrackId track{};
    juce::String title;
    juce::ComboBox output_port, output_channel;
    std::array<juce::ComboBox, 3> patch;
    std::vector<MidiOutputRoute> destinations, output_list;
    std::optional<MidiOutputRoute> shown_output;
    juce::ComboBox midi_port, midi_channel;
    std::optional<MidiRoute> shown_route;
    std::vector<MidiRoute> routes, port_list;
    juce::ComboBox type;
    juce::TextButton reset{"Restore Defaults"}, preview{"Audition"};
    struct Tools final : juce::Component {
        Tools() { setInterceptsMouseClicks(false, true); }
        void resized() override { arrange(); }
        std::function<void()> arrange;
    };
    TagButton tag{theme}; // The label, or the last preset without one.
    Tools tools;          // Holds the tag and the Restart switch, so it goes before them.
    bool taggable{};
    void arrange_tools() {
        const auto area = tools.getLocalBounds();
        tag.setBounds(area.withLeft(std::max(0, area.getWidth() - 220)));
        restart_button.setBounds(area.withLeft(std::max(0, area.getWidth() - 108)));
    }
    void announce() {
        if (titled) titled(fault ? juce::String(fault->reason) : title, fault.has_value());
    }
    PresetButton presets{state, theme};
    ControlPanels rows{theme};
    juce::Viewport scroll;
    const InstrumentProvider* showing{};
    std::vector<const InstrumentProvider*> available;
    std::vector<DeviceOffer> offered;
    std::vector<std::unique_ptr<Field>> fields;
    std::vector<std::unique_ptr<BindingField>> bindings;
    std::vector<std::unique_ptr<Offer>> offers; // Of a provider without a sample panel, which shows its own.
    std::unique_ptr<DevicePanel> panel; // Shows the controls of `fields`, so it goes before them.
    std::shared_ptr<const Project> bound_project;

    // Places binding rows, waveforms and grouped control panels; returns the content height.
    // Panels flow left to right, wrap to the width and stretch to fill each row.
    int layout(int width, bool place) {
        int y = 0;
        if (place) rows.panels.clear();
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
            if (field->analysis) {
                const auto panel = ControlPanels::header + SourceAnalysis::height + 8;
                if (place) {
                    rows.panels.push_back({{0, y, width, panel}, "Analysis"});
                    field->analysis->setBounds(8, y + ControlPanels::header + 4, width - 16, SourceAnalysis::height);
                }
                y += panel;
            }
        }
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
        abandon_drag();
        panel.reset();
        fields.clear();
        bindings.clear();
        offers.clear();
        bound_project.reset();
        showing = provider;
        scroll.setViewPosition(0, 0);
        if (!provider) return;
        const bool dedicated = panels && panels->has(provider->id); // It places the audio of the instrument itself.
        for (const auto& descriptor : provider->audio_bindings) {
            auto& field = *bindings.emplace_back(std::make_unique<BindingField>(descriptor));
            const auto label = juce::String(std::string(descriptor.label));
            field.label.setText(label, juce::dontSendNotification);
            field.control.setTitle(label);
            field.control.onChange = [this, &field] {
                const auto choice = field.control.getSelectedId();
                const auto& tracks = state.view.project->tracks;
                const auto owner = std::ranges::find(tracks, track, &Track::id);
                if (choice > 0 && owner != tracks.end())
                    commit(bind_audio(state.devices, *owner, field.descriptor, choice == 1 ? AudioAssetId{} : field.choices[static_cast<std::size_t>(choice - 2)]),
                           state.view.revision);
            };
            if (!dedicated) {
                rows.addAndMakeVisible(field.label);
                rows.addAndMakeVisible(field.control);
            }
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
                if (dedicated) continue;
                rows.addAndMakeVisible(*field.markers);
                field.analysis = std::make_unique<SourceAnalysis>(theme, *provider, descriptor.id, *field.markers);
                field.analysis->invoke = [this, &field](std::vector<DeviceInvocation> calls) {
                    const auto gesture = std::exchange(field.gesture, std::nullopt);
                    if (gesture && gesture->generation != state.generation) { refresh(); return; }
                    std::vector<Command> commands;
                    for (const auto& call : calls)
                        commands.push_back(InvokeDeviceOperation{gesture ? gesture->target : track, std::string(call.operation),
                                                                 encode_operation_arguments(call.arguments)});
                    commit(commands, gesture ? gesture->base : state.view.revision);
                };
                field.analysis->report = [this](const juce::String& message) { if (report) report(message); };
                rows.addAndMakeVisible(*field.analysis);
            }
        }
        if (!has_markers() || dedicated)
            for (const auto& operation : provider->operations) {
                if (!operation.offered || operation.reads_audio || operation.arguments.size() > 1) continue;
                auto& offer = *offers.emplace_back(std::make_unique<Offer>(operation));
                offer.run = [this, id = std::string(operation.id)](std::vector<DeviceParameter> arguments) {
                    abandon_drag();
                    apply(InvokeDeviceOperation{track, id, encode_operation_arguments(arguments)});
                };
                addAndMakeVisible(*offer.control);
            }
        if (panels) {
            panel = panels->make({.theme = theme, .provider = *provider, .control = [this](std::string_view parameter, ControlLook look) -> juce::Component& {
                const auto found = std::ranges::find(showing->parameters, parameter, &ParameterDescriptor::id);
                jassert(found != showing->parameters.end());
                return *add_field(*found, showing->id, look).control;
            }, .invoke = [this](std::vector<DeviceInvocation> calls) {
                std::vector<Command> commands;
                for (const auto& call : calls)
                    commands.push_back(InvokeDeviceOperation{track, std::string(call.operation), encode_operation_arguments(call.arguments)});
                commit(commands, state.view.revision);
            }, .source = [this](std::string_view binding) {
                const auto found = std::ranges::find_if(bindings, [&](const auto& field) { return field->descriptor.id == binding; });
                jassert(found != bindings.end() && (*found)->markers);
                return DevicePanelHost::Source{(*found)->control, *(*found)->markers};
            }, .play = [this](unsigned velocity) { if (play) play(track, velocity); }});
            if (panel) {
                rows.addAndMakeVisible(*panel);
                panel->sendLookAndFeelChange();
                return;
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

    Field& add_field(const ParameterDescriptor& descriptor, std::string_view type_id, std::optional<ControlLook> look = {}) {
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
        auto made = make_device_control(descriptor, theme, cell_width - 8,
            [this, &field] { field.gesture = Gesture{track, state.view.revision, state.generation}; },
            [this, &field, write](ParameterValue value, bool dragged) {
                if (!dragged) { if (!field.gesture) write(value); return; }
                if (const auto gesture = std::exchange(field.gesture, std::nullopt)) {
                    write(value, gesture);
                    // After a commit there is nothing to take back. A rejected one returns to the saved value.
                    if (showing->in_place_changes && hear) hear(gesture->target, {}, nullptr);
                }
            },
            !showing->in_place_changes ? std::function<void(const ParameterValue*)>{} : [this, &field](const ParameterValue* value) {
                if (!value) {
                    abandon_drag();
                    refresh();
                } else if (field.gesture && field.gesture->generation == state.generation && hear) {
                    hear(field.gesture->target, field.descriptor.id, value);
                    if (panel) panel->hear(field.descriptor.id, *value);
                }
            }, look.value_or(ControlLook::standard));
        field.control = std::move(made.component);
        field.update = [&field, update = std::move(made.update)](const ParameterValue& value) {
            if (!field.gesture) update(value);
        };
        field.control->setTitle(label);
        if (look) return field; // The panel places and labels it.
        rows.addAndMakeVisible(field.label);
        rows.addAndMakeVisible(*field.control);
        field.control->sendLookAndFeelChange();
        return field;
    }

    void apply(Command command) {
        const std::array commands{std::move(command)};
        commit(commands, state.view.revision);
    }

    void commit(std::span<const Command> commands, Revision base) {
        try { state.commit(commands, base); }
        catch (const std::exception& e) { if (report) report(error_text(e)); }
        refresh();
    }
};

} // namespace kj::ui
