#include "ChannelRack.hpp"
#include "KitPicker.hpp"

#include <charconv>

namespace kj::ui {

void ChannelRack::edit_text(juce::String title, juce::String label, juce::String initial,
                            std::function<void(const juce::String&)> submit) {
    auto* dialog = new juce::AlertWindow(title, {}, juce::MessageBoxIconType::NoIcon, this);
    dialog->setLookAndFeel(&theme);
    dialog->addTextEditor("value", initial, label);
    dialog->addButton("Apply", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    const SafePointer<ChannelRack> rack(this);
    const SafePointer<juce::AlertWindow> window(dialog);
    const auto base = state.view.revision;
    const auto project_generation = state.generation;
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([rack, window, submit = std::move(submit),
                                                                      base, project_generation](int result) {
        if (result != 1 || !rack || !window) return;
        if (rack->state.generation != project_generation || rack->state.view.revision != base) {
            if (rack->report) rack->report("The project changed. Reopen this edit.");
            return;
        }
        rack->perform([&] { submit(window->getTextEditorContents("value")); });
    }), true);
}

void ChannelRack::pattern_menu() {
    const auto* pattern = selected_pattern();
    if (!pattern) return;
    const auto id = pattern->id;
    const auto base = state.view.revision;
    const auto project_generation = state.generation;
    const auto& placements = state.view.project->pattern_placements;
    juce::PopupMenu menu;
    menu.addItem(1, "Rename...");
    menu.addItem(2, "Set Length...");
    menu.addItem(3, "Duplicate Pattern");
    menu.addItem(4, "Delete Unused Pattern",
                 std::ranges::find(placements, id, &PatternPlacement::pattern) == placements.end());
    const SafePointer<ChannelRack> rack(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(more),
        [rack, id, base, project_generation](int action) {
            if (!rack || action == 0 || rack->state.generation != project_generation || rack->state.view.revision != base) return;
            const auto* current = find_pattern(*rack->state.view.project, id);
            if (!current) return;
            if (action == 1) {
                rack->edit_text("Rename Pattern", "Name", juce::String(current->name), [rack, id](const auto& value) {
                    rack->state.commit({RenamePattern{id, value.toStdString()}});
                });
            } else if (action == 2) {
                rack->edit_text("Pattern Length", "Enter ticks or whole bars (for example 2 bars)",
                    juce::String(current->length.value),
                    [rack, id](const auto& value) {
                        const auto input = value.trim().toLowerCase().toStdString();
                        std::int64_t length{};
                        const auto result = std::from_chars(input.data(), input.data() + input.size(), length);
                        if (result.ec != std::errc{}) throw Error(ErrorCode::invalid, "Enter a whole number");
                        const std::string_view suffix(result.ptr, input.data() + input.size());
                        if (suffix == " bar" || suffix == " bars") {
                            const auto ticks = rack->state.view.project->meters.front().meter.bar_ticks();
                            if (length <= 0 || length > max_tick / ticks)
                                throw Error(ErrorCode::invalid, "Pattern length is out of range");
                            length *= ticks;
                        } else if (!suffix.empty()) {
                            throw Error(ErrorCode::invalid, "Enter ticks or a number followed by bars");
                        }
                        rack->state.commit({ResizePattern{id, {length}}});
                    });
            } else if (action == 3) {
                rack->perform([&] { rack->select({rack->state.commit({DuplicatePattern{id, current->name}}).front()}); });
            } else {
                rack->perform([&] { rack->state.commit({RemovePattern{id}}); });
            }
        });
}

void ChannelRack::lane_menu() {
    const auto* lane = selected_lane();
    if (!lane) return;
    const auto* pattern = selected_pattern();
    const auto pattern_id = pattern->id;
    const auto lane_id = lane->id;
    const auto row = static_cast<std::size_t>(lane - pattern->lanes.data());
    const auto base = state.view.revision;
    const auto project_generation = state.generation;
    juce::PopupMenu menu;
    menu.addItem(1, "Rename Lane...");
    menu.addItem(2, "Bind to Track...");
    menu.addItem(3, "Move Lane Up", row > 0);
    menu.addItem(4, "Move Lane Down", row + 1 < pattern->lanes.size());
    menu.addItem(5, "Delete Lane");
    const SafePointer<ChannelRack> rack(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(lane_actions),
        [rack, pattern_id, lane_id, row, base, project_generation](int action) {
            if (!rack || action == 0 || rack->state.generation != project_generation ||
                rack->state.view.revision != base || rack->state.selection.pattern_lane != lane_id) return;
            if (action == 1) {
                rack->edit_text("Rename Lane", "Name", juce::String(rack->selected_lane()->name),
                    [rack, pattern_id, lane_id](const auto& value) {
                        rack->state.commit({RenamePatternLane{pattern_id, lane_id, value.toStdString()}});
                    });
            } else if (action == 2) {
                rack->track_menu(true);
            } else if (action == 3 || action == 4) {
                rack->perform([&] {
                    rack->state.commit({ReorderPatternLane{pattern_id, lane_id, action == 3 ? row - 1 : row + 1}});
                });
            } else {
                rack->perform([&] { rack->state.commit({RemovePatternLane{pattern_id, lane_id}}); });
            }
        });
}

void ChannelRack::track_menu(bool rebind) {
    const auto* pattern = selected_pattern();
    if (!pattern) return;
    const auto pattern_id = pattern->id;
    const auto lane_id = state.selection.pattern_lane;
    const auto base = state.view.revision;
    const auto project_generation = state.generation;
    const auto& tracks = state.view.project->tracks;
    const auto count = static_cast<int>(tracks.size());
    juce::PopupMenu menu, new_track;
    std::vector<std::pair<std::string, std::string>> choices;
    constexpr int first_sound = 1 << 20; // Above every track and instrument.
    std::vector<OfferedSound> offered;
    std::vector<std::pair<juce::String, juce::PopupMenu>> sound_menus;
    for (int i = 0; i < count; ++i) {
        const auto& track = tracks[static_cast<std::size_t>(i)];
        menu.addItem(i + 1, juce::String(track.name) + " / " + juce::String(device_label(state.devices, track.instrument)));
    }
    if (!rebind) {
        const auto label = [](std::string_view name, std::string_view format) {
            auto text = std::string(name);
            if (!format.empty()) text += "   /   " + std::string(format);
            return text;
        };
        for (const auto* provider : state.devices.instruments())
            choices.emplace_back(provider->id, label(provider->name, provider->format));
        for (const auto& offer : state.offers.pending(state.devices, true))
            choices.emplace_back(offer.type, label(offer.name, offer.format));
        int next = count;
        for (const auto& choice : choices) new_track.addItem(++next, juce::String(choice.second));
        // An instrument that sorts its sounds into groups also offers a track with one sound, and several sounds at once.
        next = first_sound;
        for (const auto* provider : state.devices.instruments()) {
            const auto* operation = sound_operation(*provider);
            if (!operation) continue;
            const auto& sounds = operation->arguments.front();
            juce::PopupMenu single, kits;
            add_choices(single, sounds, next);
            for (std::size_t i = 0; i < sounds.choices.size(); ++i, ++next) offered.push_back({provider, operation, sounds.choices[i], false});
            for (const auto group : choice_groups(sounds)) {
                kits.addItem(next++, juce::String(std::string(group)) + "...");
                offered.push_back({provider, operation, {0, group, group}, true});
            }
            const auto name = juce::String(std::string(provider->name));
            sound_menus.push_back({name + " Sound", single});
            sound_menus.push_back({name + " Kit", kits});
        }
        menu.addSubMenu("New Instrument Track", new_track);
        for (const auto& [name, part] : sound_menus) menu.addSubMenu("New " + name, part);
    }
    const SafePointer<ChannelRack> rack(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(rebind ? lane_actions : lane_add),
        [rack, pattern_id, lane_id, base, project_generation, count, rebind, choices, offered](int item) {
            if (!rack || item == 0 || rack->state.generation != project_generation ||
                rack->state.view.revision != base || rack->state.selection.pattern != pattern_id) return;
            if (item >= first_sound) {
                const auto index = static_cast<std::size_t>(item - first_sound);
                if (index >= offered.size()) return;
                const auto& sound = offered[index];
                if (sound.kit) rack->choose_kit(sound);
                else rack->perform([&] { rack->add_sounds(sound, std::array{sound.choice}); });
                return;
            }
            rack->perform([&] {
                auto& state = rack->state;
                std::vector<std::uint64_t> ids;
                TrackId created_track;
                if (item <= count) {
                    const auto& track = state.view.project->tracks[static_cast<std::size_t>(item - 1)];
                    if (rebind) {
                        if (state.selection.pattern_lane != lane_id) return;
                        state.commit({BindPatternLane{pattern_id, lane_id, track.id}});
                        return;
                    }
                    ids = state.commit({AddPatternLane{pattern_id, track.id, track.name}});
                } else {
                    const auto index = static_cast<std::size_t>(item - count - 1);
                    if (index >= choices.size()) return;
                    const auto& [type, label] = choices[index];
                    // A discovered plug-in loads on first use.
                    state.offers.ensure(state.devices, type);
                    if (!rack) return;
                    const auto name = label + " " + std::to_string(count + 1);
                    std::vector<Command> commands{AddTrack{name}};
                    created_track = {state.preview(commands, base, 1).created.front()};
                    commands.emplace_back(AssignInstrument{created_track, type});
                    commands.emplace_back(AddPatternLane{pattern_id, created_track, name});
                    ids = state.commit(commands, base);
                }
                state.selection.pattern_lane = {ids.back()};
                if (state.selection.editing_pattern_lane)
                    state.selection.choose_lane(pattern_id, *rack->selected_lane());
                state.publish();
                if (created_track.value != 0 && rack->edit_instrument) rack->edit_instrument(created_track);
            });
        });
}

void ChannelRack::add_sounds(const OfferedSound& from, std::span<const ParameterChoice> sounds, const std::string& group) {
    const auto pattern_id = state.selection.pattern;
    if (sounds.empty() || !pattern_id.value) return;
    const auto base = state.view.revision;
    std::vector<Command> commands;
    if (!group.empty()) commands.emplace_back(AddGroup{group});
    for (const auto& sound : sounds) commands.emplace_back(AddTrack{std::string(sound.label)});
    // The IDs that these commands create, to use them in the same undo step.
    const auto made = state.preview(commands, base, commands.size()).created;
    const std::size_t first = group.empty() ? 0 : 1;
    for (std::size_t i = 0; i < sounds.size(); ++i) {
        const TrackId track{made[first + i]};
        const std::array arguments{DeviceParameter{std::string(from.operation->arguments.front().id), sounds[i].value}};
        commands.emplace_back(AssignInstrument{track, std::string(from.provider->id)});
        commands.emplace_back(InvokeDeviceOperation{track, std::string(from.operation->id), encode_operation_arguments(arguments)});
        if (first) commands.emplace_back(SetOutput{track, GroupId{made.front()}});
        commands.emplace_back(AddPatternLane{pattern_id, track, std::string(sounds[i].label)});
    }
    const auto ids = state.commit(commands, base);
    state.selection.pattern_lane = {ids.back()};
    if (state.selection.editing_pattern_lane) state.selection.choose_lane(pattern_id, *selected_lane());
    state.publish();
}

void ChannelRack::choose_kit(const OfferedSound& from) {
    auto picker = std::make_unique<KitPicker>(theme, from.operation->arguments.front(), from.choice.group);
    const SafePointer<ChannelRack> rack(this);
    const SafePointer<KitPicker> shown(picker.get());
    picker->hear = [rack, from](std::int32_t sound) {
        if (!rack || !rack->hear) return;
        const auto state = rack->state.devices.effective(rack->state.devices.defaults(from.provider->id));
        const std::array arguments{DeviceParameter{std::string(from.operation->arguments.front().id), sound}};
        rack->hear(from.operation->mutate({state, {}, arguments}));
    };
    picker->accept = [rack, from, shown, generation = state.generation, pattern = state.selection.pattern](const std::vector<ParameterChoice>& chosen) {
        if (rack && rack->state.generation == generation && rack->state.selection.pattern == pattern)
            rack->perform([&] { rack->add_sounds(from, chosen, std::string(from.choice.group)); });
        if (shown)
            if (auto* box = shown->findParentComponentOfClass<juce::CallOutBox>()) box->dismiss();
    };
    juce::CallOutBox::launchAsynchronously(std::move(picker), lane_add.getScreenBounds(), nullptr);
}

} // namespace kj::ui
