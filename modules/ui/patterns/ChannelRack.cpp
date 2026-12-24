#include "ChannelRack.hpp"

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
    menu.addItem(4, "Remove Unused Pattern",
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
    menu.addItem(5, "Remove Lane");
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
    for (int i = 0; i < count; ++i) {
        const auto& track = tracks[static_cast<std::size_t>(i)];
        menu.addItem(i + 1, juce::String(track.name) + " / " + juce::String(device_label(state.devices, track.instrument)));
    }
    if (!rebind) {
        for (const auto* provider : state.devices.instruments()) choices.emplace_back(provider->id, provider->name);
        for (const auto& offer : state.offers.pending(state.devices, true)) choices.emplace_back(offer.type, offer.name);
        int next = count;
        for (const auto& choice : choices) new_track.addItem(++next, juce::String(choice.second));
        menu.addSubMenu("New Instrument Track", new_track);
    }
    const SafePointer<ChannelRack> rack(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(rebind ? lane_actions : lane_add),
        [rack, pattern_id, lane_id, base, project_generation, count, rebind, choices](int item) {
            if (!rack || item == 0 || rack->state.generation != project_generation ||
                rack->state.view.revision != base || rack->state.selection.pattern != pattern_id) return;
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

} // namespace kj::ui
