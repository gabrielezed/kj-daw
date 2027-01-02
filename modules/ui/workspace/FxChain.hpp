#pragma once

#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"
#include "../components/InsertRow.hpp"
#include "../components/LampButton.hpp"
#include "../components/LoadReadout.hpp"
#include "../components/PresetButton.hpp"
#include "../components/RestartSwitch.hpp"
#include "../transport/DeviceHosting.hpp"

namespace kj::ui {

inline juce::String channel_label(const Project& project, std::uint64_t channel) {
    if (channel == 0) return "Master";
    for (const auto& group : project.groups) if (group.id.value == channel) return "Group " + juce::String::fromUTF8(group.name.c_str());
    for (const auto& track : project.tracks) if (track.id.value == channel) return juce::String::fromUTF8(track.name.c_str());
    return {};
}

// The insert chain of one track, group or master, in processing order. Every control maps to an insert
// command against the displayed revision. A click opens an effect and a drag moves it. Editors are opened by the workspace.
class FxChain final : public juce::Component {
public:
    std::function<void(Command, Revision)> apply;
    std::function<void(std::uint64_t, SlotId)> open_editor;
    std::function<bool(std::string_view)> has_editor;
    std::function<void()> scan;
    std::function<void(const juce::String&)> report;
    std::function<void(const juce::String&)> notify; // Good news, such as an exported preset.
    std::function<juce::String(std::uint64_t, SlotId)> timing;

    std::function<std::vector<HostingRecord>()> hosting;
    std::function<void(const HostingRecord&)> restart;
    std::function<std::optional<CpuLoad>(std::uint64_t, SlotId)> load;

    void refresh_hosts() {
        const auto* chain = slots();
        const auto editors = state.editors();
        const auto records = hosting ? hosting() : std::vector<HostingRecord>{};
        bool layout_changed = false;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto& row = rows[i];
            if (chain && i < chain->size())
                layout_changed |= row.editor.update(editors, owner, (*chain)[i].id.value);
            else row.editor.setVisible(false);
            const auto match = std::ranges::find_if(records, [&](const HostingRecord& record) {
                return chain && i < chain->size() && record.channel == owner && record.slot == (*chain)[i].id &&
                       record.type == (*chain)[i].type && *record.reason;
            });
            const bool show_fault = match != records.end();
            layout_changed |= show_fault != row.restart.isVisible();
            row.restart.setVisible(show_fault);
            // A faulted effect is silent and shows its switch instead.
            const bool measured = load && !show_fault && chain && i < chain->size() && !(*chain)[i].bypass;
            layout_changed |= row.load.show(measured ? load(owner, (*chain)[i].id) : std::nullopt);
            row.fault.reset();
            if (!show_fault) continue;
            row.fault = *match;
            const auto restarting = std::string_view(match->state) == "restarting";
            row.restart.setEnabled(match->restartable);
            row.restart.setButtonText(restarting ? "Restarting" : "Restart");
            row.restart.setTooltip(juce::String(match->reason) + ". Restart from the last committed settings.");
            row.restart.setTitle("Restart insert " + juce::String(static_cast<int>(i + 1)));
        }
        if (layout_changed) resized();
    }

    void refresh_timing() {
        refresh_hosts();
        const auto* slot = current();
        if (!slot || slot->state.type.empty()) return;
        const auto& fault = rows[static_cast<std::size_t>(active)].fault;
        const auto text = fault ? (std::string_view(fault->state) == "restarting" ?
                        juce::String("Restoring committed settings...") :
                        juce::String(fault->reason) + ". Restart or bypass this insert.") :
                        !state.devices.processor_effect(slot->type) ? juce::String("Unavailable plug-in. Check the Scan Report.")
                        : slot->bypass ? juce::String("Bypassed. No delay added.")
                        : effects_bypass(*state.view.project, owner) ? juce::String("The whole chain is bypassed.")
                        : timing ? timing(owner, slot->id) : juce::String("Timing unavailable");
        control.setText(text, juce::dontSendNotification);
    }

    FxChain(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("FX chain");
        setSize(440, 8 * 2 + 28 + 8 + static_cast<int>(rows.size()) * 30 + 6 + 84);
        setWantsKeyboardFocus(true);
        for (auto* child : std::array<juce::Component*, 7>{&power, &add, &remove, &bypass, &presets, &control, &value})
            addAndMakeVisible(child);
        add.setTooltip("Add an effect to the end of the chain");
        drag.chain = [this] { return InsertDrag::describe(owner, state.generation, slots()); };
        drag.bounds = [this](std::size_t row) { return rows[row].bounds; };
        drag.changed = [this] { repaint(); };
        drag.drop = [this](SlotId slot, unsigned position) {
            chosen = slot;
            submit(MoveInsert{owner, slot, position});
        };
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto& row = rows[i];
            addChildComponent(row.power);
            addChildComponent(row.name);
            addChildComponent(row.editor);
            row.editor.onClick = [this, i] {
                const auto* chain = slots();
                if (chain && i < chain->size() && open_editor) open_editor(owner, (*chain)[i].id);
            };
            addChildComponent(row.restart);
            row.load.attach(theme);
            addChildComponent(row.load);
            row.restart.onClick = [this, i] {
                const auto fault = rows[i].fault;
                if (fault && fault->restartable && generation == state.generation && restart) restart(*fault);
            };
            row.power.setClickingTogglesState(false);
            row.power.setTooltip("Enable or bypass this effect");
            row.power.onClick = [this, i] {
                select(static_cast<int>(i));
                toggle_bypass();
            };
            row.name.attach(drag, i);
            row.name.setWantsKeyboardFocus(false); // The chain has the keys: arrows select, Enter opens.
            row.name.colors = &theme.colors;
            row.name.onClick = [this, i] {
                select(static_cast<int>(i));
                open_selected();
            };
            row.name.menu = [this, i] {
                select(static_cast<int>(i));
                show_row_menu();
            };
        }
        add.onClick = [this] { show_add_menu(); };
        remove.onClick = [this] { if (current()) submit(RemoveInsert{owner, current()->id}); };
        bypass.onClick = [this] { toggle_bypass(); };
        power.setTitle("Effects of the whole chain");
        power.onClick = [this] { submit(BypassEffects{owner, power.getToggleState()}); };
        presets.target = [this]() -> std::optional<PresetButton::Target> {
            const auto* slot = current();
            return slot ? std::optional(PresetButton::Target{owner, slot->id}) : std::nullopt;
        };
        presets.apply = [this](Command command) { submit(std::move(command)); };
        presets.report = [this](const juce::String& text) { if (report) report(text); };
        presets.done = [this](const juce::String& text) { if (notify) notify(text); };
        value.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        value.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
        value.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 72, 20);
        value.onDragStart = [this] { abandoned = false; gesture = base; };
        value.onDragEnd = [this] {
            if (std::exchange(abandoned, false)) refresh();
            if (!gesture || !current()) return;
            const auto start = *gesture;
            gesture.reset();
            if (apply) apply(SetInsert{owner, current()->id, static_cast<int>(value.getValue())}, start);
        };
        value.onValueChange = [this] {
            if (!gesture && !abandoned && current()) submit(SetInsert{owner, current()->id, static_cast<int>(value.getValue())});
        };
    }

    std::uint64_t channel() const noexcept { return owner; }

    void show(std::uint64_t channel_id) {
        if (owner != channel_id) { active = 0; chosen = {}; }
        owner = channel_id;
        refresh();
    }

    juce::String title() const { return "FX  /  " + channel_label(*state.view.project, owner); }
    // Ends the movement of an effect or of the knob without an edit.
    bool cancel_drag() {
        const bool turning = gesture.has_value();
        gesture.reset();
        abandoned |= turning;
        if (turning) refresh();
        return drag.cancel() || turning;
    }

    // Returns false once the displayed channel no longer exists.
    bool refresh() {
        const auto* chain = slots();
        base = state.view.revision;
        generation = state.generation;
        drag.check();
        if (!chain) {
            for (auto& row : rows) { row.power.setVisible(false); row.name.setVisible(false); row.editor.setVisible(false); row.restart.setVisible(false); row.load.setVisible(false); }
            return false;
        }
        count = static_cast<int>(chain->size());
        // The selection stays on its effect when the order changes.
        if (const auto found = std::ranges::find(*chain, chosen, &Insert::id); found != chain->end())
            active = static_cast<int>(found - chain->begin());
        if (active >= count) active = count - 1;
        if (active < 0 && count) active = 0;
        chosen = current() ? current()->id : SlotId{};
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto& row = rows[i];
            const bool used = static_cast<int>(i) < count;
            row.power.setVisible(used);
            row.name.setVisible(used);
            if (!used) continue;
            const auto& slot = (*chain)[i];
            const auto name = describe(slot);
            row.name.setButtonText(juce::String(static_cast<int>(i + 1)) + "   " + name + (slot.bypass ? "   (bypassed)" : ""));
            row.name.tag = slot.tags.empty() ? TagText{} : TagText{slot.tags, settings_mark(slot.state, slot.value)};
            const auto& tag = row.name.tag;
            row.name.setTitle("Insert " + juce::String(static_cast<int>(i + 1)) + " " + name +
                              (tag.shown.isEmpty() ? juce::String() : ", " + tag.shown + (tag.outdated ? ", may be out of date" : "")));
            row.name.setTooltip((tag.details.isEmpty() ? juce::String() : tag.details + "\n") + "Click or Enter to open. Up/Down selects. Drag to reorder (Alt+Up, Alt+Down). Delete/Backspace removes");
            row.name.setToggleState(static_cast<int>(i) == active, juce::dontSendNotification);
            row.power.setButtonText(slot.bypass ? "off" : "on");
            row.power.setToggleState(!slot.bypass, juce::dontSendNotification);
            row.power.setTitle((slot.bypass ? "Enable " : "Bypass ") + name);
        }
        refresh_hosts();
        const auto* slot = current();
        const bool off = effects_bypass(*state.view.project, owner);
        power.setToggleState(!off, juce::dontSendNotification);
        for (auto& row : rows) row.power.setAlpha(off ? 0.45f : 1.0f); // Each keeps its own switch, and none of them plays.
        add.setEnabled(count < static_cast<int>(max_chain));
        remove.setEnabled(slot != nullptr);
        bypass.setEnabled(slot != nullptr);
        bypass.setButtonText(slot && slot->bypass ? "Enable" : "Bypass");
        const auto* kernel = slot ? state.devices.effect(slot->type) : nullptr;
        presets.setEnabled(slot && !slot->state.type.empty() && state.devices.processor_effect(slot->type));
        value.setVisible(kernel != nullptr);
        if (kernel) {
            control.setText(juce::String(std::string(kernel->control)), juce::dontSendNotification);
            value.setRange(kernel->minimum, kernel->maximum, 1);
            if (!gesture) value.setValue(slot->value, juce::dontSendNotification);
        } else if (slot && !slot->state.type.empty()) {
            refresh_timing();
        } else {
            control.setText(slot ? "Unavailable effect" : "The chain is empty. Add an effect.", juce::dontSendNotification);
        }
        resized();
        repaint();
        return true;
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
    }
    void paintOverChildren(juce::Graphics& g) override { drag.paint(g, theme.colors); }

    void resized() override {
        auto area = getLocalBounds().reduced(10, 8);
        auto toolbar = area.removeFromTop(28);
        power.setBounds(toolbar.removeFromLeft(72).reduced(2, 0));
        const auto width = toolbar.getWidth() / 4;
        for (auto* button : std::array<juce::TextButton*, 4>{&add, &bypass, &presets, &remove}) button->setBounds(toolbar.removeFromLeft(width).reduced(2, 0));
        area.removeFromTop(8);
        for (auto& row : rows) {
            auto line = area.removeFromTop(30).reduced(0, 2);
            row.bounds = line;
            row.power.setBounds(line.removeFromLeft(44));
            line.removeFromLeft(4);
            if (row.restart.isVisible()) row.restart.setBounds(line.removeFromRight(112).reduced(3, 0));
            if (row.editor.isVisible()) row.editor.setBounds(line.removeFromRight(126).reduced(3, 0));
            if (row.load.isVisible()) row.load.setBounds(line.removeFromRight(98).reduced(3, 0));
            row.name.setBounds(line);
        }
        area.removeFromTop(6);
        if (value.isVisible()) value.setBounds(area.removeFromRight(84));
        control.setBounds(area.removeFromTop(24));
    }

    bool keyPressed(const juce::KeyPress& key) override {
        if (key == juce::KeyPress::escapeKey) return cancel_drag(); // Otherwise the panel closes.
        const bool alt = key.getModifiers().isAltDown() && !key.getModifiers().isCtrlDown();
        if (alt && key.isKeyCode(juce::KeyPress::upKey)) { move(-1); return true; }
        if (alt && key.isKeyCode(juce::KeyPress::downKey)) { move(1); return true; }
        if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey) { remove.triggerClick(); return true; }
        if (key == juce::KeyPress::upKey) { select(std::max(0, active - 1)); return true; }
        if (key == juce::KeyPress::downKey) { select(std::min(count - 1, active + 1)); return true; }
        if (key == juce::KeyPress::returnKey) { open_selected(); return true; }
        return false;
    }

private:
    struct Row {
        juce::TextButton power;
        InsertRow name;
        juce::Rectangle<int> bounds;
        RestartSwitch restart;
        EditorSwitch editor;
        LoadReadout load;
        std::optional<HostingRecord> fault;
    };
    WorkspaceState& state;
    Theme& theme;
    InsertDrag drag;
    std::array<Row, max_chain> rows;
    juce::Label control;
    juce::TextButton add{"+ Add FX"}, remove{"Remove"}, bypass{"Bypass"};
    PresetButton presets{state, theme};
    LampButton power{theme, "Chain", "Bypass the whole chain, or turn it on again. Each effect keeps its own switch"};
    juce::Slider value;
    std::optional<Revision> gesture;
    bool abandoned{}; // Escape ended a movement of the knob whose button is still down.
    std::uint64_t owner{}, generation{};
    Revision base{};
    int count{}, active{};
    SlotId chosen{}; // The effect at `active`, wherever it moves.

    const std::vector<Insert>* slots() const { return find_chain(*state.view.project, owner); }
    juce::String describe(const Insert& slot) const {
        if (const auto* kernel = state.devices.effect(slot.type)) return juce::String(std::string(kernel->name));
        if (const auto* processor = state.devices.processor_effect(slot.type)) return juce::String(std::string(processor->name));
        return "Unavailable  " + juce::String(slot.type);
    }
    const Insert* current() const {
        const auto* chain = slots();
        return chain && active >= 0 && active < static_cast<int>(chain->size()) ? &(*chain)[static_cast<std::size_t>(active)] : nullptr;
    }
    void submit(Command command) {
        if (generation == state.generation && apply) apply(std::move(command), base);
    }
    void select(int index) {
        const auto* chain = slots();
        active = index;
        chosen = chain && index >= 0 && index < static_cast<int>(chain->size()) ? (*chain)[static_cast<std::size_t>(index)].id : SlotId{};
        refresh();
    }
    void move(int delta) {
        const auto* slot = current();
        const auto position = active + delta;
        if (!slot || position < 0 || position >= count) return;
        submit(MoveInsert{owner, slot->id, static_cast<unsigned>(position)});
    }
    void toggle_bypass() {
        if (const auto* slot = current()) submit(BypassInsert{owner, slot->id, !slot->bypass});
    }
    void open_selected() {
        const auto* slot = current();
        if (openable(slot) && open_editor) open_editor(owner, slot->id);
    }
    void edit_label() {
        if (const auto* slot = current()) ask_label(*this, theme, state, slot->tags, SetInsertLabel{owner, slot->id, {}}, apply, report);
    }
    // A missing plug-in or a single control has nothing to open.
    bool openable(const Insert* slot) const {
        return slot && !slot->state.type.empty() && has_editor && has_editor(slot->type);
    }
    void show_row_menu() {
        const auto* slot = current();
        if (!slot) return;
        enum Choice { open = 1, toggle, preset, describe_it, take_out };
        juce::PopupMenu menu;
        menu.addItem(open, "Open", openable(slot));
        menu.addItem(toggle, slot->bypass ? "Enable" : "Bypass");
        menu.addItem(preset, "Presets", presets.isEnabled());
        menu.addItem(describe_it, slot->tags.label.text.empty() ? "Add Label..." : "Edit Label...");
        menu.addSeparator();
        menu.addItem(take_out, "Remove");
        menu.showMenuAsync(juce::PopupMenu::Options().withMousePosition(),
            [guard = juce::Component::SafePointer<FxChain>(this), channel = owner, session = generation, id = slot->id](int choice) {
                // The chain can change while the menu is open.
                if (!guard || !choice || guard->owner != channel || guard->generation != session) return;
                const auto* chain = guard->slots();
                if (!chain) return;
                const auto found = std::ranges::find(*chain, id, &Insert::id);
                if (found == chain->end()) return;
                guard->select(static_cast<int>(found - chain->begin()));
                if (choice == open) guard->open_selected();
                else if (choice == toggle) guard->toggle_bypass();
                else if (choice == preset) guard->presets.triggerClick();
                else if (choice == describe_it) guard->edit_label();
                else guard->submit(RemoveInsert{channel, id});
            });
    }
    void show_add_menu() {
        juce::PopupMenu menu;
        const auto statics = state.devices.effects();
        // Loaded plug-in effects first, then discovered ones that load when chosen.
        std::vector<std::pair<std::string, juce::String>> plugins;
        const auto label = [](std::string_view name, std::string_view publisher, std::string_view format) {
            auto text = juce::String(std::string(name)) +
                        (publisher.empty() ? juce::String() : "   /   " + juce::String(std::string(publisher)));
            if (!format.empty()) text << "   /   " << juce::String(std::string(format));
            return text;
        };
        for (const auto* p : state.devices.processor_effects())
            plugins.emplace_back(p->id, label(p->name, p->publisher, p->format));
        for (const auto& offer : state.offers.pending(state.devices, false))
            plugins.emplace_back(offer.type, label(offer.name, offer.publisher, offer.format));
        std::ranges::stable_sort(plugins, [](const auto& a, const auto& b) {
            return a.second.compareIgnoreCase(b.second) < 0;
        });
        menu.addSectionHeader("Built-in");
        if (statics.empty()) menu.addItem(-1, "None", false);
        else for (std::size_t i = 0; i < statics.size(); ++i) menu.addItem(static_cast<int>(i + 1), juce::String(std::string(statics[i]->name)));
        menu.addSectionHeader("Plug-ins");
        if (plugins.empty()) menu.addItem(-1, "No plug-in effects found", false);
        else for (std::size_t i = 0; i < plugins.size(); ++i) menu.addItem(static_cast<int>(1000 + i), plugins[i].second);
        if (scan) {
            menu.addSeparator();
            menu.addItem(100000, "Rescan Plug-ins");
        }
        juce::Component::SafePointer<FxChain> guard(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&add),
            [guard, statics, plugins](int choice) {
                if (!guard || choice <= 0) return;
                if (choice == 100000) { if (guard->scan) guard->scan(); return; }
                if (choice >= 1000 && static_cast<std::size_t>(choice - 1000) < plugins.size()) {
                    const auto& type = plugins[static_cast<std::size_t>(choice - 1000)].first;
                    try { guard->state.offers.ensure(guard->state.devices, type); }
                    catch (const std::exception& e) { if (guard->report) guard->report(error_text(e)); return; }
                    if (!guard) return;
                    guard->active = guard->count;
                    guard->chosen = {};
                    guard->submit(AddInsert{guard->owner, type, 0});
                } else if (choice < 1000 && static_cast<std::size_t>(choice - 1) < statics.size()) {
                    const auto* p = statics[static_cast<std::size_t>(choice - 1)];
                    guard->active = guard->count;
                    guard->chosen = {};
                    guard->submit(AddInsert{guard->owner, std::string(p->id), p->initial});
                }
            });
    }
};

} // namespace kj::ui
