#pragma once

#include "../core/WorkspaceState.hpp"
#include "../components/InsertRow.hpp"
#include "SendRow.hpp"

namespace kj::ui {

// Only navigation is local. Every operation targets the displayed revision.
class SignalPath final : public juce::Component {
    WorkspaceState& state;
    Theme& theme;
    juce::ComboBox channel, output, add_send, effects;
    std::vector<GroupId> unused; // Groups that the track does not feed with a send yet.
    std::vector<std::unique_ptr<SendRow>> send_rows;
    std::size_t send_count{};
    juce::Component send_list;
    juce::Viewport send_scroll;
    InsertDrag reorder;
    std::array<InsertRow, max_chain> rows;
    int count{}, active{-1};
    juce::Label heading, chain_title, send_title;
    juce::TextButton add{"+ Group"}, remove{"Delete"}, bypass{"Bypass"}, drop{"Remove"};
    juce::Slider parameter;
    juce::Label out_label, control;
    struct Gesture {
        Revision revision;
        std::uint64_t generation, owner;
        SlotId slot;
    };
    std::optional<Gesture> drag;
    bool cancelled{};
    GroupId selected{}, parent{}; // The parent track, as an output of its child.
    static constexpr int parent_item = max_groups + 2; // After the master and every group.
    TrackId track{};
    SlotId slot{};
    Revision base{};
    std::uint64_t generation{}, owner{};
    const std::optional<TrackId> only; // Shows the output and sends of this track alone, whatever is selected.
    static constexpr auto quiet = juce::dontSendNotification;

    void submit(Command cmd) {
        if (generation == state.generation) apply(std::move(cmd), base);
    }
    GroupId destination(const juce::ComboBox& box) const {
        const auto i = box.getSelectedItemIndex();
        if (i <= 0) return {};
        return state.view.project->groups.at(static_cast<std::size_t>(i - 1)).id;
    }
    const std::vector<Insert>* shown_chain() const {
        const auto& p = *state.view.project;
        for (const auto& g : p.groups) if (selected == g.id) return &g.inserts;
        for (const auto& t : p.tracks) if (track == t.id) return &t.inserts;
        return nullptr;
    }
    void move(int delta) {
        const auto position = active + delta;
        if (active >= 0 && position >= 0 && position < count)
            submit(MoveInsert{owner, slot, static_cast<unsigned>(position)});
    }
public:
    std::function<void(Command, Revision)> apply;
    std::function<void()> changed;
    std::function<void(const Command*)> preview;
    SignalPath(WorkspaceState& workspace, Theme& appearance, std::optional<TrackId> routing_of = {}) : state(workspace), theme(appearance), only(routing_of) {
        for (auto* child : std::array<juce::Component*, 15>{&channel, &output, &add_send, &heading, &chain_title, &effects,
             &add, &remove, &bypass, &drop, &parameter, &out_label, &send_title, &send_scroll, &control})
            addAndMakeVisible(child);
        channel.setTitle("Signal path");
        output.setTitle("Output destination");
        add_send.setTitle("Add send");
        add_send.setTextWhenNothingSelected("+ Send");
        send_title.setText("SENDS", quiet);
        send_title.setFont(font(13, true));
        send_scroll.setTitle("Sends");
        send_scroll.setViewedComponent(&send_list, false);
        send_scroll.setScrollBarsShown(true, false);
        send_scroll.setScrollBarThickness(8);
        heading.setText("SIGNAL PATH", quiet);
        chain_title.setText("INSERTS", quiet);
        heading.setFont(font(14, true));
        chain_title.setFont(font(13, true));
        setWantsKeyboardFocus(true);
        reorder.chain = [this] { return InsertDrag::describe(owner, state.generation, shown_chain()); };
        reorder.bounds = [this](std::size_t row) { return rows[row].getBounds(); };
        reorder.changed = [this] { repaint(); };
        reorder.drop = [this](SlotId moved, unsigned position) {
            slot = moved;
            submit(MoveInsert{owner, moved, position});
        };
        for (std::size_t i = 0; i < rows.size(); ++i) {
            addAndMakeVisible(rows[i]);
            rows[i].attach(reorder, i);
            rows[i].setTooltip("Drag to reorder (Alt+Up, Alt+Down)");
            rows[i].onClick = [this, i] { select(static_cast<int>(i)); };
        }
        effects.setTitle("Add insert");
        parameter.setWantsKeyboardFocus(true);
        parameter.onDragStart = [this] { cancelled = false; drag = Gesture{base, generation, owner, slot}; };
        parameter.onDragEnd = [this] {
            const auto prior = drag;
            drag.reset();
            if (cancelled || !prior || prior->generation != generation || prior->revision != base ||
                prior->owner != owner || prior->slot != slot) refresh();
            else parameter.onValueChange();
            if (preview) preview(nullptr);
        };
        out_label.setText("Output", quiet);
        effects.setTextWhenNothingSelected("+ Insert");

        for (auto* effect : state.devices.effects()) effects.addItem(juce::String(std::string(effect->name)), effects.getNumItems() + 1);
        channel.onChange = [this] { selected = destination(channel); slot = {}; refresh(); changed(); };
        add.onClick = [this] { submit(AddGroup{"Group " + std::to_string(state.view.project->next_id)}); };
        remove.onClick = [this] { submit(RemoveGroup{selected}); };
        output.onChange = [this] { submit(SetOutput{track, output.getSelectedId() == parent_item ? parent : destination(output)}); };
        add_send.onChange = [this] {
            const auto index = add_send.getSelectedItemIndex();
            if (index < 0) return;
            const auto target = unused.at(static_cast<std::size_t>(index));
            add_send.setSelectedId(0, quiet);
            submit(AddSend{track, target, 0});
        };
        effects.onChange = [this] {
            const auto index = effects.getSelectedItemIndex();
            if (index < 0) return;
            const auto* p = state.devices.effects().at(static_cast<std::size_t>(index));
            effects.setSelectedId(0, quiet);
            submit(AddInsert{owner, std::string(p->id), p->initial});
        };

        drop.onClick = [this] { submit(RemoveInsert{owner, slot}); };
        bypass.onClick = [this] { submit(BypassInsert{owner, slot, !bypass.getToggleState()}); };
        parameter.onValueChange = [this] { if (!drag) submit(SetInsert{owner, slot, static_cast<int>(parameter.getValue())}); };
        if (!only) return;
        for (auto* child : std::array<juce::Component*, 9>{&channel, &heading, &chain_title, &effects, &add, &remove, &bypass, &drop, &control}) child->setVisible(false);
        for (auto& button : rows) button.setVisible(false);
    }
    void paintOverChildren(juce::Graphics& g) override { reorder.paint(g, theme.colors); }
    bool keyPressed(const juce::KeyPress& key) override {
        if (key.getModifiers().isAltDown() && !key.getModifiers().isCtrlDown() && active >= 0) {
            if (key.isKeyCode(juce::KeyPress::upKey)) { move(-1); return true; }
            if (key.isKeyCode(juce::KeyPress::downKey)) { move(1); return true; }
        }
        if (key != juce::KeyPress::escapeKey) return false;
        if (reorder.cancel()) return true;
        if (!drag) return false;
        cancelled = true;
        if (preview) preview(nullptr);
        refresh();
        return true;
    }
    void follow_track() { selected = {}; refresh(); }
    void inspect(GroupId group) { selected = group; refresh(); changed(); }
    GroupId group() const { return selected; }
    void select(int index) {
        if (const auto* inserts = shown_chain()) show(*inserts, index);
        else show({}, -1);
    }
    void show(const std::vector<Insert>& chain, int index) {
        if (index < 0 && !chain.empty()) index = 0;
        const auto* current = index >= 0 && index < static_cast<int>(chain.size()) ?
            &chain[static_cast<std::size_t>(index)] : nullptr;
        slot = current ? current->id : SlotId{};
        active = current ? index : -1;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            rows[i].setEnabled(static_cast<int>(i) < count);
            rows[i].setToggleState(static_cast<int>(i) == active, quiet);
        }
        drop.setEnabled(current != nullptr);
        bypass.setEnabled(current != nullptr);
        bypass.setToggleState(current && current->bypass, quiet);
        const auto* provider = current ? state.devices.effect(current->type) : nullptr;
        parameter.setVisible(provider && !only);
        control.setText(provider ? juce::String(std::string(provider->control)) : current ? "Unavailable" : "", quiet);
        if (provider) {
            parameter.setTitle(juce::String(std::string(provider->control)));
            parameter.setRange(provider->minimum, provider->maximum, 1);
            parameter.setValue(current->value, quiet);
        }
    }
    void refresh() {
        const auto& p = *state.view.project;
        const auto shown = only.value_or(state.selection.track);
        if (track != shown || generation != state.generation) selected = {};
        generation = state.generation;
        base = state.view.revision;
        track = shown;
        const auto t = std::ranges::find(p.tracks, track, &Track::id);
        const auto g = std::ranges::find(p.groups, selected, &Group::id);
        const bool bus = g != p.groups.end();
        if (!bus) selected = {};
        owner = bus ? selected.value : t == p.tracks.end() ? 0 : track.value;
        reorder.check();
        count = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            rows[i].setButtonText(juce::String(static_cast<int>(i + 1)) + "  -");
        for (auto* box : {&channel, &output, &add_send}) box->clear(quiet);
        const auto label = t == p.tracks.end() ? juce::String("Select track") : "Track / " + juce::String(t->name);
        channel.addItem(label.length() > 24 ? label.substring(0, 22) + ".." : label, 1);
        channel.setTooltip(bus ? juce::String(g->name) : label);
        output.addItem("Master", 1);
        unused.clear();
        for (const auto& item : p.groups) {
            const auto id = channel.getNumItems() + 1;
            for (auto* box : {&channel, &output}) box->addItem(juce::String(item.name), id);
            if (selected == item.id) channel.setSelectedId(id, quiet);
            if (!bus && t != p.tracks.end()) {
                if (item.id == t->output) output.setSelectedId(id, quiet);
                if (!find_send(*t, item.id)) {
                    unused.push_back(item.id);
                    add_send.addItem(juce::String(item.name), static_cast<int>(unused.size()));
                }
            }
        }
        parent = {};
        if (!bus && t != p.tracks.end())
            if (const auto above = std::ranges::find(p.tracks, t->parent, &Track::id); above != p.tracks.end()) {
                parent = {above->id.value};
                output.addItem("Parent / " + juce::String(above->name), parent_item);
                if (plays_into_parent(*t)) output.setSelectedId(parent_item, quiet);
            }
        if (!bus) channel.setSelectedId(1, quiet);
        if (!output.getSelectedId()) output.setSelectedId(1, quiet);
        add.setEnabled(p.groups.size() < max_groups);
        remove.setEnabled(bus);
        output.setEnabled(!bus && owner && (parent.value || !p.groups.empty()));
        send_count = !bus && t != p.tracks.end() ? t->sends.size() : 0;
        add_send.setEnabled(!unused.empty() && send_count < max_sends);
        add_send.setTooltip(p.groups.empty() ? "Add a group to send this track to it" : "Send this track to one more group. A track has at most " +
                            juce::String(static_cast<int>(max_sends)) + " sends.");
        while (send_rows.size() < send_count) {
            auto& added = send_rows.emplace_back(std::make_unique<SendRow>(state, theme, true));
            added->apply = [this](Command command, Revision revision) { if (generation == state.generation) apply(std::move(command), revision); };
            added->preview = [this](const Command* command) { if (preview) preview(command); };
            send_list.addAndMakeVisible(*added);
            added->sendLookAndFeelChange();
        }
        for (std::size_t i = 0; i < send_rows.size(); ++i) {
            send_rows[i]->setVisible(i < send_count);
            if (i < send_count) send_rows[i]->refresh(*t, t->sends[i]);
        }
        resized();
        const auto* inserts = shown_chain();
        effects.setEnabled(inserts && inserts->size() < max_chain && effects.getNumItems());
        int index = -1;
        const bool off = inserts && effects_bypass(*state.view.project, owner);
        if (inserts) for (const auto& item : *inserts) {
            const auto* effect = state.devices.effect(item.type);
            const auto id = count + 1;
            if (item.id == slot) index = id - 1;
            rows[static_cast<std::size_t>(count++)].setButtonText(juce::String(id) + "  " + (effect ? juce::String(std::string(effect->name)) : juce::String(item.type)) +
                          (item.bypass ? " [off]" : off ? " [chain off]" : ""));
        }
        select(index);
    }
    void resized() override {
        auto area = getLocalBounds().reduced(10, 5);
        if (only) {
            const auto line = [&] { return area.removeFromTop(30).reduced(0, 2); };
            auto r = line();
            out_label.setBounds(r.removeFromLeft(90));
            output.setBounds(r);
            r = line();
            send_title.setBounds(r.removeFromLeft(90));
            add_send.setBounds(r);
            place_sends(area);
            return;
        }
        // Three sends always have their place, so that most tracks keep the inserts where they are.
        const auto lines = static_cast<int>(rows.size()) + 9;
        const auto wanted = std::max(3, static_cast<int>(send_count)) * SendRow::full_height;
        const auto step = std::clamp((area.getHeight() - wanted) / lines, 22, 32);
        const auto row = [&] { return area.removeFromTop(step).reduced(0, 1); };
        heading.setBounds(row());
        channel.setBounds(row());
        auto r = row();
        add.setBounds(r.removeFromLeft(r.getWidth() / 2).reduced(1, 0));
        remove.setBounds(r.reduced(1, 0));
        r = row();
        out_label.setBounds(r.removeFromLeft(90));
        output.setBounds(r);
        r = row();
        send_title.setBounds(r.removeFromLeft(90));
        add_send.setBounds(r);
        place_sends(area.removeFromTop(std::clamp(area.getHeight() - step * (lines - 5), 0, wanted)));
        r = row();
        chain_title.setBounds(r.removeFromLeft(90));
        effects.setBounds(r);
        for (auto& button : rows) button.setBounds(row());
        r = row();
        for (auto* button : {&bypass, &drop})
            button->setBounds(r.removeFromLeft(area.getWidth()/2).reduced(1, 0));
        control.setBounds(row());
        parameter.setBounds(row());
    }

private:
    void place_sends(juce::Rectangle<int> place) {
        send_scroll.setBounds(place);
        const auto total = static_cast<int>(send_count) * SendRow::full_height;
        const auto width = send_scroll.getWidth() - (total > send_scroll.getHeight() ? send_scroll.getScrollBarThickness() : 0);
        send_list.setSize(width, total);
        for (std::size_t i = 0; i < send_count; ++i)
            send_rows[i]->setBounds(0, static_cast<int>(i) * SendRow::full_height, width, SendRow::full_height);
    }
};
}
