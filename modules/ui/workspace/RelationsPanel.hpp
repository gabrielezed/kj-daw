#pragma once

#include "../components/LampButton.hpp"
#include "../core/WorkspaceState.hpp"

#include <array>
#include <cmath>

namespace kj::ui {

// ADR-093: the role of the selected track and what is known about it and other tracks. An agent proposes, the musician
// confirms or rejects here. Every control makes one public edit.
class RelationsPanel final : public juce::Component, private juce::ListBoxModel {
public:
    RelationsPanel(WorkspaceState& workspace, Theme& appearance)
        : state(workspace), theme(appearance),
          every(appearance, "ALL TRACKS", "List the relations of every track, for example to review what an agent proposed") {
        setTitle("Track relations");
        constexpr std::array<const char*, 6> role_names{"NONE", "INSTRUMENT", "TAKE", "MIC", "DIRECT", "ROOM"};
        constexpr std::array<const char*, 6> role_help{"No role", "An instrument or voice, with its takes or microphones below",
            "One performance, with its microphones below", "A microphone", "A direct input, without a microphone", "A room or ambient microphone"};
        for (std::size_t i = 0; i < roles.size(); ++i) {
            roles[i] = std::make_unique<LampButton>(theme, role_names[i], role_help[i]);
            roles[i]->setTitle("Role " + juce::String(role_names[i]).toLowerCase());
            roles[i]->onClick = [this, i] { submit(SetTrackRole{track, static_cast<TrackRole>(i)}); };
            addAndMakeVisible(*roles[i]);
        }
        constexpr std::array<const char*, 3> state_names{"PROPOSED", "CONFIRMED", "REJECTED"};
        constexpr std::array<const char*, 3> state_help{"Not decided yet", "This is right", "This is wrong. It stays here, so that nobody proposes it again."};
        for (std::size_t i = 0; i < states.size(); ++i) {
            states[i] = std::make_unique<LampButton>(theme, state_names[i], state_help[i]);
            states[i]->setTitle("Relation " + juce::String(state_names[i]).toLowerCase());
            states[i]->onClick = [this, i] { submit(SetRelationState{chosen, static_cast<RelationState>(i)}); };
            addAndMakeVisible(*states[i]);
        }
        every.setTitle("Relations of all tracks");
        every.onClick = [this] {
            every.setToggleState(!every.getToggleState(), quiet);
            load();
        };
        list.setModel(this);
        list.setTitle("Relations");
        list.setRowHeight(42);
        kind.setTitle("New relation");
        // Bleed has a direction, so it reads both ways here.
        for (const auto* name : {"Other take of", "Double of", "Same source as", "Bleeds into", "Picks up"}) kind.addItem(name, kind.getNumItems() + 1);
        kind.setSelectedId(3, quiet);
        kind.onChange = [this] { enable(); };
        other.setTitle("Related track");
        other.setTextWhenNothingSelected("Choose a track");
        other.onChange = [this] { enable(); };
        add.setTitle("Add relation");
        add.onClick = [this] { create(); };
        measure.setTooltip("Compare the two recordings and save how much later one hears the sound, and whether its polarity is opposite");
        measure.onClick = [this] { submit(MeasureRelation{chosen}); };
        remove.setTitle("Remove relation");
        remove.setTooltip("Forget this relation. An agent may propose it again. Rejected keeps it from doing so.");
        remove.onClick = [this] { submit(RemoveRelation{chosen}); };
        note.setTitle("Relation note");
        note.setTextToShowWhenEmpty("Note", theme.colors.muted);
        note.onReturnKey = note.onFocusLost = [this] { write_note(); };
        note.onEscapeKey = [this] { load(); };
        for (auto* child : std::array<juce::Component*, 8>{&every, &list, &kind, &other, &add, &measure, &remove, &note}) addAndMakeVisible(child);
        setSize(600, 480);
        load();
    }
    ~RelationsPanel() override {
        note.onFocusLost = nullptr;
        list.setModel(nullptr);
    }

    std::function<void(Command, Revision)> apply;

    // Follows the selected track and every edit, also those of agents. What the musician is typing stays.
    void refresh() {
        if (base == state.view.revision && generation == state.generation && track == state.selection.track) return;
        load();
    }
    std::size_t visible_relations() const { return rows.size(); }
    void select(std::size_t row) { list.selectRow(static_cast<int>(row)); }
    juce::String details() const {
        const auto* item = current();
        return item ? describe(*item) : juce::String();
    }
    void choose(int kind_id, TrackId target) {
        kind.setSelectedId(kind_id, quiet);
        const auto found = std::ranges::find(others, target);
        other.setSelectedId(found == others.end() ? 0 : static_cast<int>(found - others.begin()) + 1, quiet);
        enable();
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        const auto heading = [&](const juce::String& value, juce::Rectangle<int> area) { text(g, value, area, theme.colors.muted, 11, true); };
        text(g, track.value ? path_of(track) : juce::String("Select a track"), title_area, theme.colors.ink, 14, true);
        heading("ROLE", role_area);
        heading("RELATIONS", list_area);
        heading("NEW", new_area);
        if (rows.empty())
            text(g, every.getToggleState() ? "No relations in this project yet." : "Nothing is known about this track yet.",
                 list.getBounds().reduced(10, 0).withHeight(32), theme.colors.muted, 12);
    }
    void paintOverChildren(juce::Graphics& g) override {
        if (rows.empty()) return;
        g.setColour(theme.colors.line);
        g.drawRect(list.getBounds());
    }
    void lookAndFeelChanged() override {
        note.setTextToShowWhenEmpty("Note", theme.colors.muted);
        note.applyColourToAllText(theme.colors.ink); // Text keeps the color it was typed in.
    }
    void resized() override {
        auto area = getLocalBounds().reduced(12, 8);
        const auto gap = [&](int height) { area.removeFromTop(height); };
        title_area = area.removeFromTop(24);
        gap(4);
        role_area = area.removeFromTop(16);
        auto row = area.removeFromTop(26);
        const auto spread = [](auto& buttons, juce::Rectangle<int> line) {
            // A longer name gets more room.
            const auto share = [](const auto& button) { return 4 + button->getName().length(); };
            int left = 0;
            for (const auto& button : buttons) left += share(button);
            for (auto& button : buttons) {
                const auto part = share(button);
                button->setBounds(line.removeFromLeft(line.getWidth() * part / left).withTrimmedRight(4));
                left -= part;
            }
        };
        spread(roles, row.withTrimmedRight(-4));
        gap(10);
        row = area.removeFromTop(22);
        every.setBounds(row.removeFromRight(110));
        list_area = row;
        gap(4);
        row = area.removeFromBottom(26);
        new_area = row.removeFromLeft(44);
        add.setBounds(row.removeFromRight(70));
        kind.setBounds(row.removeFromLeft(140).withTrimmedRight(4));
        other.setBounds(row.withTrimmedRight(4));
        area.removeFromBottom(12);
        note.setBounds(area.removeFromBottom(26));
        area.removeFromBottom(6);
        row = area.removeFromBottom(26);
        remove.setBounds(row.removeFromRight(76));
        measure.setBounds(row.removeFromRight(86).withTrimmedRight(4));
        spread(states, row);
        area.removeFromBottom(6);
        list.setBounds(area);
    }

private:
    static constexpr auto quiet = juce::dontSendNotification;
    WorkspaceState& state;
    Theme& theme;
    Revision base{};
    std::uint64_t generation{};
    TrackId track{};
    RelationId chosen{};
    std::vector<Relation> rows;
    std::vector<TrackId> others;
    std::array<std::unique_ptr<LampButton>, 6> roles;
    std::array<std::unique_ptr<LampButton>, 3> states;
    LampButton every;
    juce::ListBox list;
    juce::ComboBox kind, other;
    juce::TextButton add{"+ Add"}, measure{"Measure"}, remove{"Remove"};
    juce::TextEditor note;
    juce::Rectangle<int> title_area, role_area, list_area, new_area;

    void submit(Command command) {
        if (generation == state.generation && apply) apply(std::move(command), base);
        load(); // A refused edit leaves the lamps as they were.
    }
    const Relation* current() const {
        const auto found = std::ranges::find(rows, chosen, &Relation::id);
        return found == rows.end() ? nullptr : &*found;
    }
    // Microphones have the same names on many instruments, so a track is named with the tracks that hold it.
    juce::String path_of(TrackId id) const {
        const auto& tracks = state.view.project->tracks;
        juce::String path;
        for (std::size_t level = 0; id.value && level < tracks.size(); ++level) {
            const auto found = std::ranges::find(tracks, id, &Track::id);
            if (found == tracks.end()) break;
            path = juce::String(found->name) + (path.isEmpty() ? "" : " / ") + path;
            id = found->parent;
        }
        return path;
    }
    juce::String sentence(const Relation& item) const {
        const auto swap = item.to == track; // Read from the selected track.
        const auto subject = swap && item.kind != RelationKind::bleed ? item.to : item.from;
        const auto object = subject == item.from ? item.to : item.from;
        constexpr std::array<const char*, 4> verbs{"other take of", "double of", "same source as", "bleeds into"};
        return path_of(subject) + "   " + verbs[static_cast<std::size_t>(item.kind)] + "   " + path_of(object);
    }
    juce::String describe(const Relation& item) const {
        juce::String line = item.author == RelationAuthor::agent ? "Agent" : "You";
        if (item.measured) {
            if (const auto now = heard_pair(*state.view.project, item)) {
                const auto milliseconds = static_cast<double>(std::abs(now->delay_us)) / 1000;
                line << "  /  " << (now->delay_us == 0 ? juce::String("Together")
                    : path_of(now->delay_us > 0 ? item.to : item.from).fromLastOccurrenceOf(" / ", false, false) + " is " +
                      juce::String(milliseconds, 2) + " ms later");
                line << (now->inverted ? ", opposite polarity" : ", same polarity");
                if (!item.measured->clear()) line << " (uncertain, listen)";
            } else line << "  /  Measured, but the items no longer play together";
        }
        if (!item.note.empty()) line << "  /  " << juce::String(item.note);
        return line;
    }

    void load() {
        const auto& project = *state.view.project;
        const bool moved = generation != state.generation || track != state.selection.track;
        base = state.view.revision;
        generation = state.generation;
        track = state.selection.track;
        const auto found = std::ranges::find(project.tracks, track, &Track::id);
        if (found == project.tracks.end()) track = {};
        for (std::size_t i = 0; i < roles.size(); ++i) {
            roles[i]->setEnabled(track.value != 0);
            roles[i]->setToggleState(track.value && static_cast<std::size_t>(found->role) == i, quiet);
        }
        rows.clear();
        for (const auto& item : project.relations)
            if (every.getToggleState() || (track.value && (item.from == track || item.to == track))) rows.push_back(item);
        // What waits for a decision comes first, and what was refused last.
        std::ranges::stable_sort(rows, {}, &Relation::state);
        const auto target = moved ? TrackId{} : other.getSelectedItemIndex() >= 0 ? others.at(static_cast<std::size_t>(other.getSelectedItemIndex())) : TrackId{};
        others.clear();
        other.clear(quiet);
        for (const auto& item : project.tracks) {
            if (item.id == track) continue;
            others.push_back(item.id);
            other.addItem(path_of(item.id), static_cast<int>(others.size()));
            if (item.id == target) other.setSelectedId(static_cast<int>(others.size()), quiet);
        }
        list.updateContent();
        const auto kept = std::ranges::find(rows, chosen, &Relation::id);
        const auto row = rows.empty() ? -1 : kept == rows.end() ? 0 : static_cast<int>(kept - rows.begin());
        if (row < 0) list.deselectAllRows();
        else list.selectRow(row);
        show();
        list.repaint();
        repaint();
    }
    void show() {
        const auto row = list.getSelectedRow();
        const auto before = chosen;
        chosen = row >= 0 && static_cast<std::size_t>(row) < rows.size() ? rows[static_cast<std::size_t>(row)].id : RelationId{};
        const auto* item = current();
        for (std::size_t i = 0; i < states.size(); ++i) {
            states[i]->setEnabled(item != nullptr);
            states[i]->setToggleState(item && static_cast<std::size_t>(item->state) == i, quiet);
        }
        measure.setEnabled(item && measurable(item->kind));
        remove.setEnabled(item != nullptr);
        note.setEnabled(item != nullptr);
        if (before != chosen || !note.hasKeyboardFocus(true)) note.setText(item ? juce::String(item->note) : juce::String(), false);
        enable();
    }
    void enable() { add.setEnabled(track.value && kind.getSelectedId() > 0 && other.getSelectedItemIndex() >= 0); }
    void write_note() {
        const auto* item = current();
        const auto value = note.getText().trim().toStdString();
        if (item && value != item->note) submit(SetRelationNote{chosen, value});
    }
    void create() {
        const auto index = other.getSelectedItemIndex();
        if (index < 0 || !track.value) return;
        auto from = track, to = others.at(static_cast<std::size_t>(index));
        const auto choice = std::clamp(kind.getSelectedId(), 1, 5);
        if (choice == 5) std::swap(from, to);
        const auto created = static_cast<RelationKind>(std::min(choice, 4) - 1);
        submit(AddRelation{created, from, to, RelationState::confirmed, RelationAuthor::musician, {}});
        if (const auto* made = find_relation(*state.view.project, created, from, to))
            if (const auto row = std::ranges::find(rows, made->id, &Relation::id); row != rows.end()) list.selectRow(static_cast<int>(row - rows.begin()));
    }

    int getNumRows() override { return static_cast<int>(rows.size()); }
    void selectedRowsChanged(int) override { show(); }
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) override {
        if (row < 0 || static_cast<std::size_t>(row) >= rows.size()) return;
        const auto& item = rows[static_cast<std::size_t>(row)];
        g.fillAll(selected ? theme.colors.accent.withAlpha(0.18f) : row % 2 ? theme.colors.alternate : theme.colors.well);
        // The lamp shines when confirmed, waits in the focus color when proposed and is dark when rejected.
        const auto lamp = juce::Rectangle<float>(9.0f, 9.0f).withCentre({14.0f, static_cast<float>(height) / 2});
        const auto lit = item.state == RelationState::confirmed ? theme.colors.accent : theme.colors.focus;
        if (item.state != RelationState::rejected) {
            g.setColour(lit.withAlpha(0.3f));
            g.fillEllipse(lamp.expanded(3.0f));
        }
        g.setColour(item.state == RelationState::rejected ? theme.colors.backdrop : lit);
        g.fillEllipse(lamp);
        g.setColour(theme.colors.line);
        g.drawEllipse(lamp, 1.0f);
        text(g, sentence(item), {28, 4, width - 36, 18}, item.state == RelationState::rejected ? theme.colors.muted : theme.colors.ink, 13, true);
        text(g, describe(item), {28, 22, width - 36, 16}, theme.colors.muted, 11);
        g.setColour(theme.colors.line);
        g.drawHorizontalLine(height - 1, 0, static_cast<float>(width));
    }
};

} // namespace kj::ui
