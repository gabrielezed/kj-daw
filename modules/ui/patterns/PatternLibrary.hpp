#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"

#include <array>

namespace kj::ui {

class PatternLibrary final : public juce::Component, private juce::ListBoxModel {
public:
    PatternLibrary(WorkspaceState& project, Theme& appearance) : state(project), theme(appearance) {
        setTitle("MIDI pattern library");
        list.setModel(this);
        list.setTitle("Patterns");
        list.setRowHeight(42);
        addAndMakeVisible(list);
        for (auto* button : buttons()) addAndMakeVisible(*button);
        create.onClick = [this] { perform([&] { add_pattern(AddSource{"MIDI Pattern", {4 * bar}}); }); };
        edit.onClick = [this] { edit_pattern(false); };
        properties.onClick = [this] { edit_pattern(true); };
        place.onClick = [this] { place_pattern(); };
        copy.onClick = [this] { perform([&] {
            if (const auto* source = selected()) {
                auto name = source->name;
                if (name.size() <= 155) name += " Copy";
                add_pattern(DuplicateSource{source->id, std::move(name)});
            }
        }); };
        remove.onClick = [this] { perform([&] {
            if (const auto* source = selected()) state.commit({RemoveSource{source->id}});
        }); };
    }

    ~PatternLibrary() override { list.setModel(nullptr); }

    std::function<Tick()> placement_tick;
    std::function<void(bool, juce::Point<int>)> opened;
    std::function<void(const juce::String&)> report;

    void refresh() {
        if (shown != state.view.project) {
            const auto prior = generation == state.generation ? selection : SourceId{};
            generation = state.generation;
            shown = state.view.project;
            list.updateContent();
            select(prior);
            list.repaint();
        }
        enable_buttons();
    }

    void apply_theme() { list.setColour(juce::ListBox::backgroundColourId, theme.colors.panel); }

    void show(SourceId id) {
        refresh();
        select(id);
        list.grabKeyboardFocus();
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        auto bounds = getLocalBounds();
        text(g, "Patterns", bounds.removeFromTop(25).reduced(8, 0), theme.colors.ink, 13, true);
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(5, 0);
        bounds.removeFromTop(25);
        auto controls = buttons();
        for (std::size_t row = 0; row < controls.size(); row += 2) {
            auto area = bounds.removeFromTop(25);
            controls[row]->setBounds(area.removeFromLeft(area.getWidth() / 2).reduced(2, 1));
            controls[row + 1]->setBounds(area.reduced(2, 1));
        }
        list.setBounds(bounds.reduced(2, 1));
    }

private:
    friend class Workspace;
    WorkspaceState& state;
    Theme& theme;
    juce::ListBox list;
    juce::TextButton create{"New"}, edit{"Edit Notes"}, properties{"Properties"},
        place{"Place at Playhead"}, copy{"Duplicate"}, remove{"Delete"};
    SourceId selection;
    std::uint64_t generation{};
    std::shared_ptr<const Project> shown;

    std::array<juce::TextButton*, 6> buttons() {
        return {&create, &edit, &properties, &place, &copy, &remove};
    }

    const MidiSource* selected() const { return find_source(*state.view.project, selection); }
    int getNumRows() override { return static_cast<int>(state.view.project->sources.size()); }

    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool active) override {
        const auto& items = state.view.project->sources;
        if (row < 0 || static_cast<std::size_t>(row) >= items.size()) return;
        const auto& source = items[static_cast<std::size_t>(row)];
        const auto& p = theme.colors;
        g.fillAll(active ? p.well.interpolatedWith(p.accent, 0.22f) : p.well);
        text(g, source.name, {8, 2, width - 16, 20}, p.ink, 13, true);
        const auto beats = static_cast<double>(source.length.value) / ticks_per_quarter;
        const auto uses = state.uses(source.id);
        text(g, juce::String(beats, beats == std::floor(beats) ? 0 : 2) + " beats  /  " +
              (uses == 0 ? juce::String("Unused") : juce::String(uses) + (uses == 1 ? " placement" : " placements")),
              {8, 21, width - 16, height - 23}, p.muted, 11);
    }

    juce::String getNameForRow(int row) override {
        const auto& items = state.view.project->sources;
        return row >= 0 && static_cast<std::size_t>(row) < items.size()
            ? juce::String(items[static_cast<std::size_t>(row)].name) : juce::String{};
    }

    void selectedRowsChanged(int row) override {
        const auto& items = state.view.project->sources;
        selection = row >= 0 && static_cast<std::size_t>(row) < items.size()
            ? items[static_cast<std::size_t>(row)].id : SourceId{};
        enable_buttons();
    }
    void listBoxItemDoubleClicked(int, const juce::MouseEvent&) override { edit_pattern(false); }
    void returnKeyPressed(int) override { edit_pattern(false); }

    void select(SourceId id) {
        const auto& project = *state.view.project;
        if (const auto* source = find_source(project, id)) {
            selection = id;
            list.selectRow(static_cast<int>(source - project.sources.data()));
        } else {
            selection = {};
            list.deselectAllRows();
        }
        enable_buttons();
    }

    void enable_buttons() {
        const auto* source = selected();
        edit.setEnabled(source != nullptr);
        properties.setEnabled(source != nullptr);
        copy.setEnabled(source != nullptr);
        remove.setEnabled(source && state.uses(source->id) == 0);
        place.setEnabled(source && state.selection.track.value != 0 && placement_tick);
    }

    void edit_pattern(bool inspect) {
        if (const auto* source = selected()) {
            state.selection.choose_source(source->id);
            state.publish();
            if (opened) opened(inspect, localPointToGlobal(properties.getBounds().getCentre()));
        }
    }

    void add_pattern(Command command) {
        const std::array commands{std::move(command)};
        const auto result = state.commit_result(commands, state.view.revision);
        select(result.created_sources.front());
        edit_pattern(false);
    }

    void place_pattern() {
        perform([&] {
            const auto* source = selected();
            if (!source || state.selection.track.value == 0 || !placement_tick) return;
            const auto track = state.selection.track;
            const auto ids = state.commit({PlaceSource{source->id, track, source->name, placement_tick()}});
            state.selection.choose(track, {ids.front()}, false);
            state.selection.piano = false;
            state.publish();
        });
    }

    template<class Action> void perform(Action action) {
        try { action(); } catch (const std::exception& e) { if (report) report(error_text(e)); }
    }
};

} // namespace kj::ui
