#pragma once

#include "../core/WorkspaceState.hpp"

namespace kj::ui {

// Only navigation is local. Every operation targets the displayed revision.
class SignalPath final : public juce::Component {
    WorkspaceState& state;
    juce::ComboBox channel, output, send, effects;
    std::array<juce::TextButton, max_chain> rows;
    int count{}, active{-1};
    juce::Label heading, chain_title;
    juce::TextButton add{"+ Group"}, remove{"Delete"}, up{"Up"}, down{"Down"}, bypass{"Bypass"}, drop{"Remove"};
    juce::Slider level, parameter;
    juce::Label out_label, send_label, control;
    struct Gesture {
        Revision revision;
        std::uint64_t generation, owner;
        SlotId slot;
    };
    std::optional<Gesture> drag;
    bool cancelled{};
    GroupId selected{};
    TrackId track{};
    SlotId slot{};
    Revision base{};
    std::uint64_t generation{}, owner{};
    static constexpr auto quiet = juce::dontSendNotification;

    void submit(Command cmd) {
        if (generation == state.generation) apply(std::move(cmd), base);
    }
    GroupId destination(const juce::ComboBox& box) const {
        const auto i = box.getSelectedItemIndex();
        if (i <= 0) return {};
        return state.view.project->groups.at(static_cast<std::size_t>(i - 1)).id;
    }
    void move(int delta) {
        const auto position = active + delta;
        if (position >= 0 && position < count)
            submit(MoveInsert{owner, slot, static_cast<unsigned>(position)});
    }
    SetSend send_command() {
        return SetSend{track, destination(send), static_cast<int>(std::lround(100 * level.getValue()))};
    }
    void set_send() { submit(send_command()); }
public:
    std::function<void(Command, Revision)> apply;
    std::function<void()> changed;
    std::function<void(const Command*)> preview;
    explicit SignalPath(WorkspaceState& workspace) : state(workspace) {
        for (auto* child : std::array<juce::Component*, 17>{&channel, &output, &send, &heading, &chain_title, &effects,
             &add, &remove, &up, &down, &bypass, &drop, &level, &parameter, &out_label, &send_label, &control})
            addAndMakeVisible(child);
        channel.setTitle("Signal path");
        output.setTitle("Output destination");
        send.setTitle("Post-fader send");
        heading.setText("SIGNAL PATH", quiet);
        chain_title.setText("INSERTS", quiet);
        heading.setFont(font(14, true));
        chain_title.setFont(font(13, true));
        for (std::size_t i = 0; i < rows.size(); ++i) {
            addAndMakeVisible(rows[i]);
            rows[i].onClick = [this, i] { select(static_cast<int>(i)); };
        }
        effects.setTitle("Add insert");
        level.setTitle("Send gain");
        level.setRange(silent_gain / 100.0, max_gain / 100.0, 0.01);
        level.setTextValueSuffix(" dB");
        level.setTextBoxStyle(juce::Slider::TextBoxRight, false, 74, 22);
        for (auto* slider : {&level, &parameter}) {
            slider->setWantsKeyboardFocus(true);
            slider->onDragStart = [this] { cancelled = false; drag = Gesture{base, generation, owner, slot}; };
            slider->onDragEnd = [this, slider] {
                const auto prior = drag;
                drag.reset();
                if (cancelled || !prior || prior->generation != generation || prior->revision != base ||
                    prior->owner != owner || prior->slot != slot) refresh();
                else slider->onValueChange();
                if (preview) preview(nullptr);
            };
        }
        out_label.setText("Output", quiet);
        send_label.setText("Post-fader", quiet);
        effects.setTextWhenNothingSelected("+ Insert");

        for (auto* effect : state.devices.effects()) effects.addItem(juce::String(std::string(effect->name)), effects.getNumItems() + 1);
        channel.onChange = [this] { selected = destination(channel); slot = {}; refresh(); changed(); };
        add.onClick = [this] { submit(AddGroup{"Group " + std::to_string(state.view.project->next_id)}); };
        remove.onClick = [this] { submit(RemoveGroup{selected}); };
        output.onChange = [this] { submit(SetOutput{track, destination(output)}); };
        send.onChange = [this] { set_send(); };
        level.onValueChange = [this] {
            if (!drag) { set_send(); return; }
            const Command edit = send_command();
            if (!cancelled && preview) preview(&edit);
        };
        effects.onChange = [this] {
            const auto index = effects.getSelectedItemIndex();
            if (index < 0) return;
            const auto* p = state.devices.effects().at(static_cast<std::size_t>(index));
            effects.setSelectedId(0, quiet);
            submit(AddInsert{owner, std::string(p->id), p->initial});
        };

        up.onClick = [this] { move(-1); };
        down.onClick = [this] { move(1); };
        drop.onClick = [this] { submit(RemoveInsert{owner, slot}); };
        bypass.onClick = [this] { submit(BypassInsert{owner, slot, !bypass.getToggleState()}); };
        parameter.onValueChange = [this] { if (!drag) submit(SetInsert{owner, slot, static_cast<int>(parameter.getValue())}); };
    }
    bool keyPressed(const juce::KeyPress& key) override {
        if (key != juce::KeyPress::escapeKey || !drag) return false;
        cancelled = true;
        if (preview) preview(nullptr);
        refresh();
        return true;
    }
    void follow_track() { selected = {}; refresh(); }
    void inspect(GroupId group) { selected = group; refresh(); changed(); }
    GroupId group() const { return selected; }
    void select(int index) {
        const auto& p = *state.view.project;
        for (const auto& g : p.groups)
            if (selected == g.id) { show(g.inserts, index); return; }
        for (const auto& t : p.tracks)
            if (track == t.id) { show(t.inserts, index); return; }
        show({}, -1);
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
        up.setEnabled(index > 0);
        down.setEnabled(index + 1 < count);
        drop.setEnabled(current != nullptr);
        bypass.setEnabled(current != nullptr);
        bypass.setToggleState(current && current->bypass, quiet);
        const auto* provider = current ? state.devices.effect(current->type) : nullptr;
        parameter.setVisible(provider != nullptr);
        control.setText(provider ? juce::String(std::string(provider->control)) : current ? "Unavailable" : "", quiet);
        if (provider) {
            parameter.setTitle(juce::String(std::string(provider->control)));
            parameter.setRange(provider->minimum, provider->maximum, 1);
            parameter.setValue(current->value, quiet);
        }
    }
    void refresh() {
        const auto& p = *state.view.project;
        if (track != state.selection.track || generation != state.generation) selected = {};
        generation = state.generation;
        base = state.view.revision;
        track = state.selection.track;
        const auto t = std::ranges::find(p.tracks, track, &Track::id);
        const auto g = std::ranges::find(p.groups, selected, &Group::id);
        const bool bus = g != p.groups.end();
        if (!bus) selected = {};
        owner = bus ? selected.value : t == p.tracks.end() ? 0 : track.value;
        count = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            rows[i].setButtonText(juce::String(static_cast<int>(i + 1)) + "     -");
        for (auto* box : {&channel, &output, &send}) box->clear(quiet);
        const auto label = t == p.tracks.end() ? juce::String("Select track") : "Track / " + juce::String(t->name);
        channel.addItem(label.length() > 24 ? label.substring(0, 22) + ".." : label, 1);
        channel.setTooltip(bus ? juce::String(g->name) : label);
        output.addItem("Master", 1);
        send.addItem("Off", 1);
        for (const auto& item : p.groups) {
            const auto id = channel.getNumItems() + 1;
            for (auto* box : {&channel, &output, &send}) box->addItem(juce::String(item.name), id);
            if (selected == item.id) channel.setSelectedId(id, quiet);
            if (!bus && t != p.tracks.end()) {
                if (item.id == t->output) output.setSelectedId(id, quiet);
                if (item.id == t->send) send.setSelectedId(id, quiet);
            }
        }
        if (!bus) channel.setSelectedId(1, quiet);
        if (!output.getSelectedId()) output.setSelectedId(1, quiet);
        if (!send.getSelectedId()) send.setSelectedId(1, quiet);
        add.setEnabled(p.groups.size() < max_groups);
        remove.setEnabled(bus);
        output.setEnabled(!bus && owner && !p.groups.empty());
        send.setEnabled(output.isEnabled());
        level.setEnabled(send.getSelectedId() > 1);
        level.setValue(!bus && owner ? t->send_gain / 100.0 : 0, quiet);
        const auto* chain = bus ? &g->inserts : owner ? &t->inserts : nullptr;
        effects.setEnabled(chain && chain->size() < max_chain && effects.getNumItems());
        int index = -1;
        if (chain) for (const auto& item : *chain) {
            const auto* effect = state.devices.effect(item.type);
            const auto id = count + 1;
            if (item.id == slot) index = id - 1;
            rows[static_cast<std::size_t>(count++)].setButtonText(juce::String(id) + "  " + (effect ? juce::String(std::string(effect->name)) : juce::String(item.type)) +
                          (item.bypass ? " [off]" : ""));
        }
        select(index);
    }
    void resized() override {
        auto area = getLocalBounds().reduced(10, 5);
        const auto step = std::clamp(area.getHeight() / (static_cast<int>(rows.size()) + 10), 22, 32);
        const auto row = [&] { return area.removeFromTop(step).reduced(0, 1); };
        heading.setBounds(row());
        channel.setBounds(row());
        auto r = row();
        add.setBounds(r.removeFromLeft(r.getWidth() / 2).reduced(1, 0));
        remove.setBounds(r.reduced(1, 0));
        area.removeFromTop(std::max(0, (area.getHeight() - step * (static_cast<int>(rows.size()) + 7)) / 3));
        r = row();
        out_label.setBounds(r.removeFromLeft(90));
        output.setBounds(r);
        r = row();
        send_label.setBounds(r.removeFromLeft(90));
        send.setBounds(r);
        level.setBounds(row());
        r = row();
        chain_title.setBounds(r.removeFromLeft(90));
        effects.setBounds(r);
        for (auto& button : rows) button.setBounds(row());
        r = row();
        for (auto* button : {&up, &down, &bypass, &drop})
            button->setBounds(r.removeFromLeft(area.getWidth()/4).reduced(1, 0));
        control.setBounds(row());
        parameter.setBounds(row());
    }
};
}
