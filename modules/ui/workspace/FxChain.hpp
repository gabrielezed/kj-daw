#pragma once

#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"
#include "../components/PresetButton.hpp"
#include "../components/RestartSwitch.hpp"
#include "../transport/DeviceHosting.hpp"

namespace kj::ui {

// The insert chain of one track, group or master, in processing order. Every control maps to an insert
// command against the displayed revision. Plug-in editors are opened by the workspace.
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
                        : timing ? timing(owner, slot->id) : juce::String("Timing unavailable");
        control.setText(text, juce::dontSendNotification);
    }

    FxChain(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("FX chain");
        setWantsKeyboardFocus(true);
        for (auto* child : std::array<juce::Component*, 10>{&heading, &add, &remove, &up, &down, &bypass, &edit, &presets, &control, &value})
            addAndMakeVisible(child);
        heading.setFont(font(15, true));
        add.setTooltip("Add an effect to the end of the chain");
        edit.setTooltip("Open the plug-in editor (double-click a slot)");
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
            row.name.onClick = [this, i] {
                const auto now = juce::Time::getMillisecondCounter();
                const bool twice = active == static_cast<int>(i) && now - clicked < 400;
                clicked = now;
                select(static_cast<int>(i));
                if (twice) open_selected();
            };
        }
        add.onClick = [this] { show_add_menu(); };
        remove.onClick = [this] { if (current()) submit(RemoveInsert{owner, current()->id}); };
        up.onClick = [this] { move(-1); };
        down.onClick = [this] { move(1); };
        bypass.onClick = [this] { toggle_bypass(); };
        edit.onClick = [this] { open_selected(); };
        presets.target = [this]() -> std::optional<PresetButton::Target> {
            const auto* slot = current();
            return slot ? std::optional(PresetButton::Target{owner, slot->id}) : std::nullopt;
        };
        presets.apply = [this](Command command) { submit(std::move(command)); };
        presets.report = [this](const juce::String& text) { if (report) report(text); };
        presets.done = [this](const juce::String& text) { if (notify) notify(text); };
        value.setSliderStyle(juce::Slider::LinearHorizontal);
        value.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
        value.onDragStart = [this] { gesture = base; };
        value.onDragEnd = [this] {
            if (!gesture || !current()) return;
            const auto start = *gesture;
            gesture.reset();
            if (apply) apply(SetInsert{owner, current()->id, static_cast<int>(value.getValue())}, start);
        };
        value.onValueChange = [this] {
            if (!gesture && current()) submit(SetInsert{owner, current()->id, static_cast<int>(value.getValue())});
        };
    }

    std::uint64_t channel() const noexcept { return owner; }

    void show(std::uint64_t channel_id) {
        if (owner != channel_id) active = 0;
        owner = channel_id;
        refresh();
    }

    // Returns false once the displayed channel no longer exists.
    bool refresh() {
        const auto* chain = slots();
        base = state.view.revision;
        generation = state.generation;
        if (!chain) {
            for (auto& row : rows) { row.power.setVisible(false); row.name.setVisible(false); row.editor.setVisible(false); row.restart.setVisible(false); }
            return false;
        }
        heading.setText("FX  /  " + juce::String(label()), juce::dontSendNotification);
        count = static_cast<int>(chain->size());
        if (active >= count) active = count - 1;
        if (active < 0 && count) active = 0;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto& row = rows[i];
            const bool used = static_cast<int>(i) < count;
            row.power.setVisible(used);
            row.name.setVisible(used);
            if (!used) continue;
            const auto& slot = (*chain)[i];
            const auto name = describe(slot);
            row.name.setButtonText(juce::String(static_cast<int>(i + 1)) + "   " + name + (slot.bypass ? "   (bypassed)" : ""));
            row.name.setTitle("Insert " + juce::String(static_cast<int>(i + 1)) + " " + name);
            row.name.setToggleState(static_cast<int>(i) == active, juce::dontSendNotification);
            row.power.setButtonText(slot.bypass ? "off" : "on");
            row.power.setToggleState(!slot.bypass, juce::dontSendNotification);
            row.power.setTitle((slot.bypass ? "Enable " : "Bypass ") + name);
        }
        refresh_hosts();
        const auto* slot = current();
        add.setEnabled(count < static_cast<int>(max_chain));
        remove.setEnabled(slot != nullptr);
        bypass.setEnabled(slot != nullptr);
        bypass.setButtonText(slot && slot->bypass ? "Enable" : "Bypass");
        up.setEnabled(slot && active > 0);
        down.setEnabled(slot && active + 1 < count);
        const auto* kernel = slot ? state.devices.effect(slot->type) : nullptr;
        edit.setEnabled(slot && !slot->state.type.empty() && has_editor && has_editor(slot->type));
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
        g.setColour(theme.colors.line);
        g.drawHorizontalLine(42, 0, static_cast<float>(getWidth()));
    }

    void resized() override {
        auto area = getLocalBounds().reduced(10, 8);
        heading.setBounds(area.removeFromTop(26));
        area.removeFromTop(10);
        auto toolbar = area.removeFromTop(28);
        const auto width = toolbar.getWidth() / 7;
        for (auto* button : std::array<juce::TextButton*, 7>{&add, &remove, &up, &down, &bypass, &edit, &presets}) button->setBounds(toolbar.removeFromLeft(width).reduced(2, 0));
        area.removeFromTop(8);
        for (auto& row : rows) {
            auto line = area.removeFromTop(30).reduced(0, 2);
            row.power.setBounds(line.removeFromLeft(44));
            line.removeFromLeft(4);
            if (row.restart.isVisible()) row.restart.setBounds(line.removeFromRight(112).reduced(3, 0));
            if (row.editor.isVisible()) row.editor.setBounds(line.removeFromRight(126).reduced(3, 0));
            row.name.setBounds(line);
        }
        area.removeFromTop(6);
        control.setBounds(area.removeFromTop(24));
        value.setBounds(area.removeFromTop(28));
    }

    bool keyPressed(const juce::KeyPress& key) override {
        if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey) { remove.triggerClick(); return true; }
        if (key == juce::KeyPress::upKey) { select(std::max(0, active - 1)); return true; }
        if (key == juce::KeyPress::downKey) { select(std::min(count - 1, active + 1)); return true; }
        if (key == juce::KeyPress::returnKey) { open_selected(); return true; }
        return false;
    }

private:
    struct Row {
        juce::TextButton power, name;
        RestartSwitch restart;
        EditorSwitch editor;
        std::optional<HostingRecord> fault;
    };
    WorkspaceState& state;
    Theme& theme;
    std::array<Row, max_chain> rows;
    juce::Label heading, control;
    juce::TextButton add{"+ Add FX"}, remove{"Remove"}, up{"Up"}, down{"Down"}, bypass{"Bypass"}, edit{"Edit"};
    PresetButton presets{state, theme};
    juce::Slider value;
    std::optional<Revision> gesture;
    std::uint64_t owner{}, generation{};
    Revision base{};
    int count{}, active{};
    juce::uint32 clicked{};

    const std::vector<Insert>* slots() const {
        const auto& project = *state.view.project;
        if (owner == 0) return &project.master_inserts;
        for (const auto& group : project.groups) if (group.id.value == owner) return &group.inserts;
        for (const auto& track : project.tracks) if (track.id.value == owner) return &track.inserts;
        return nullptr;
    }
    std::string label() const {
        const auto& project = *state.view.project;
        if (owner == 0) return "Master";
        for (const auto& group : project.groups) if (group.id.value == owner) return "Group " + group.name;
        for (const auto& track : project.tracks) if (track.id.value == owner) return track.name;
        return {};
    }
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
        active = index;
        refresh();
    }
    void move(int delta) {
        const auto* slot = current();
        const auto position = active + delta;
        if (!slot || position < 0 || position >= count) return;
        const auto id = slot->id;
        active = position;
        submit(MoveInsert{owner, id, static_cast<unsigned>(position)});
    }
    void toggle_bypass() {
        if (const auto* slot = current()) submit(BypassInsert{owner, slot->id, !slot->bypass});
    }
    void open_selected() {
        const auto* slot = current();
        if (slot && !slot->state.type.empty() && open_editor) open_editor(owner, slot->id);
    }
    void show_add_menu() {
        juce::PopupMenu menu;
        const auto statics = state.devices.effects();
        // Loaded plug-in effects first, then discovered ones that load when chosen.
        std::vector<std::pair<std::string, juce::String>> plugins;
        const auto label = [](std::string_view name, std::string_view publisher) {
            return juce::String(std::string(name)) +
                   (publisher.empty() ? juce::String() : "   /   " + juce::String(std::string(publisher)));
        };
        for (const auto* p : state.devices.processor_effects()) plugins.emplace_back(p->id, label(p->name, p->publisher));
        for (const auto& offer : state.offers.pending(state.devices, false))
            plugins.emplace_back(offer.type, label(offer.name, offer.publisher));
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
            menu.addItem(100000, "Rescan plug-ins");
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
                    guard->submit(AddInsert{guard->owner, type, 0});
                } else if (choice < 1000 && static_cast<std::size_t>(choice - 1) < statics.size()) {
                    const auto* p = statics[static_cast<std::size_t>(choice - 1)];
                    guard->active = guard->count;
                    guard->submit(AddInsert{guard->owner, std::string(p->id), p->initial});
                }
            });
    }
};

} // namespace kj::ui
