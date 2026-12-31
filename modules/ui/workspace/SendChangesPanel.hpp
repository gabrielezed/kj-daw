#pragma once

#include "../components/LampButton.hpp"
#include "../core/WorkspaceState.hpp"
#include "SoundSwitch.hpp"

#include <kj/sound_settings.hpp>

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace kj::ui {

// VARIANT-004 (ADR-133): what changed in the sound that plays, and which versions get it. Without a channel it covers the
// whole mix. A version with a value of its own is listed below the change and keeps it until its lamp is lit.
class SendChangesPanel final : public juce::Component, private juce::ListBoxModel, private juce::Timer {
public:
    using Place = std::optional<std::uint64_t>;

    SendChangesPanel(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("Send Changes");
        list.setModel(this);
        list.setTitle("Changes");
        list.setRowHeight(row_height);
        send.setTooltip("Gives the lit changes to the lit versions as one step that undo takes back. What plays now stays as it is");
        send.onClick = [this] { submit(); };
        none.setTooltip("Turn all lamps of the list off");
        none.onClick = [this] { lit.clear(); arrange(); };
        for (juce::Component* child : std::array<juce::Component*, 3>{&list, &send, &none}) addAndMakeVisible(child);
        setSize(640, 460);
        startTimer(250);
    }
    ~SendChangesPanel() override { list.setModel(nullptr); }

    std::function<void(const juce::String&, bool)> report; // The text, and whether it is a problem.

    void show(Place covers) {
        place = covers;
        targets.clear();
        lit.clear();
        fresh = true;
        lookAndFeelChanged();
        load();
    }

    // One line of the list: a change, or a version that has a value of its own for the change above it.
    struct Row {
        std::uint64_t channel{};
        std::string setting;
        std::optional<VariantId> own{};
        juce::String name, value;
        bool older{}, reaches{}; // Not among the undo steps; and whether a lit version simply follows.
        bool operator==(const Row&) const = default;
    };
    const std::vector<Row>& visible_rows() const { return rows; }
    bool is_lit(std::size_t index) const { return lit.contains(key(rows[index])); }
    void toggle(std::size_t index) {
        if (index >= rows.size()) return;
        const auto& row = rows[index];
        if (!row.own && !row.reaches) { // Only versions with a value of their own: the lamp stands for all of them.
            const bool on = !main_lit(index);
            for (auto i = index + 1; i < rows.size() && rows[i].own; ++i) on ? (void)lit.insert(key(rows[i])) : (void)lit.erase(key(rows[i]));
        } else if (!lit.erase(key(row))) lit.insert(key(row));
        arrange();
    }
    void aim(VariantId variant, bool on) {
        targets[variant.value] = on;
        arrange();
    }
    void submit() {
        try {
            const auto commands = chosen();
            if (commands.empty()) return;
            const HistoryStep step{reinterpret_cast<std::uintptr_t>(this) ^ ++sent, "Send Changes"};
            state.commit_result(commands, state.view.revision, {}, &step);
            std::set<std::pair<std::uint64_t, std::string>> settings;
            std::set<std::uint64_t> versions;
            for (const auto& command : commands) {
                const auto& each = std::get<SendSoundSettings>(command);
                for (const auto& setting : each.settings) settings.emplace(each.channel, setting);
                versions.insert(each.variant.value);
            }
            juce::StringArray names;
            for (const auto id : versions) names.add(variant({id}));
            lit.clear();
            if (report) report((settings.size() == 1 ? juce::String("Change") : juce::String(static_cast<int>(settings.size())) + " changes") +
                                   " sent  /  " + names.joinIntoString(", "), false);
        } catch (const std::exception& error) { if (report) report(error_text(error), true); }
        load();
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        const auto heading = [&](const juce::String& value, juce::Rectangle<int> area) { text(g, value, area, theme.colors.muted, 11, true); };
        text(g, title(), title_area, theme.colors.ink, 14, true);
        heading("TO", to_area);
        heading("CHANGES", list_area);
        if (rows.empty())
            text(g, buttons.empty() ? "There is only one version here. V tries another." : "The versions have the same settings.",
                 list.getBounds().reduced(10, 0).withHeight(32), theme.colors.muted, 12);
        text(g, summary, summary_area, theme.colors.muted, 12);
    }
    void paintOverChildren(juce::Graphics& g) override {
        g.setColour(theme.colors.line);
        g.drawRect(list.getBounds());
    }
    void resized() override {
        auto area = getLocalBounds().reduced(12, 8);
        title_area = area.removeFromTop(24);
        area.removeFromTop(4);
        auto line = area.removeFromTop(26);
        to_area = line.removeFromLeft(28);
        const auto width = [&](const auto& button) { return std::clamp(40 + 8 * button->getName().length(), 90, 190); };
        for (auto& button : buttons) {
            if (width(button) > line.getWidth()) {
                area.removeFromTop(4);
                line = area.removeFromTop(26).withTrimmedLeft(28);
            }
            button->setBounds(line.removeFromLeft(width(button)).withTrimmedRight(4));
        }
        area.removeFromTop(8);
        list_area = area.removeFromTop(18);
        auto foot = area.removeFromBottom(28);
        send.setBounds(foot.removeFromRight(110));
        foot.removeFromRight(6);
        none.setBounds(foot.removeFromRight(70));
        summary_area = foot;
        area.removeFromBottom(8);
        list.setBounds(area);
    }
    void lookAndFeelChanged() override {
        list.setColour(juce::ListBox::backgroundColourId, theme.colors.backdrop);
        send.setColour(juce::TextButton::buttonColourId, theme.colors.accent);
        send.setColour(juce::TextButton::textColourOffId, theme.colors.backdrop);
    }

private:
    static constexpr int row_height = 26;
    using Key = std::tuple<std::uint64_t, std::string, std::optional<std::uint64_t>>;
    static Key key(const Row& row) { return {row.channel, row.setting, row.own ? std::optional(row.own->value) : std::nullopt}; }

    WorkspaceState& state;
    Theme& theme;
    Place place;
    std::vector<SoundChange> changes;
    std::vector<Row> rows;
    std::set<Key> lit;
    std::map<std::uint64_t, bool> targets; // By hand. The others follow what is suggested.
    std::vector<VariantId> offered;
    std::vector<std::unique_ptr<LampButton>> buttons;
    std::optional<Revision> base;
    std::uint64_t generation{}, sent{};
    bool fresh{};
    juce::ListBox list;
    juce::TextButton send{"Send"}, none{"None"};
    juce::String summary;
    juce::Rectangle<int> title_area, to_area, list_area, summary_area;

    const Project& project() const { return *state.view.project; }
    juce::String variant(VariantId id) const { return juce::String::fromUTF8(variant_name(project(), id).c_str()); }
    juce::String channel_name(std::uint64_t id) const {
        if (!id) return "Master";
        const auto name = [](const auto& item) { return juce::String::fromUTF8(item.name.c_str()); };
        for (const auto& track : project().tracks) if (track.id.value == id) return name(track);
        for (const auto& group : project().groups) if (group.id.value == id) return name(group);
        return "?";
    }
    juce::String title() const {
        const auto choice = sound_choice(project(), place);
        return "From  " + (choice.active ? variant(*choice.active) : juce::String("what plays now")) + (place ? "  /  " + channel_name(*place) : juce::String("  /  Whole mix"));
    }
    bool aimed(VariantId id) const {
        const auto by_hand = targets.find(id.value);
        return by_hand != targets.end() ? by_hand->second : std::ranges::find(offered, id) != offered.end();
    }

    void timerCallback() override {
        if (isShowing() && !juce::Component::isMouseButtonDownAnywhere() && (base != state.view.revision || generation != state.generation)) load();
    }
    void load() {
        if (generation != state.generation) { targets.clear(); lit.clear(); }
        generation = state.generation;
        base = state.view.revision;
        std::vector<std::uint64_t> channels;
        for (const auto& sound : project().sounds) if (!place || sound.channel == *place) channels.push_back(sound.channel);
        const auto steps = state.steps();
        changes = sound_changes(project(), steps.undo, channels, state.devices);
        const auto choice = sound_choice(project(), place);
        offered.clear();
        for (const auto id : choice.offered) if (choice.active != id) offered.push_back(id);
        // The newest first, and what is older than the undo steps last.
        std::ranges::stable_sort(changes, {}, [](const SoundChange& each) { return each.steps.value_or(std::numeric_limits<std::size_t>::max()); });
        if (std::exchange(fresh, false)) suggest();
        buttons.clear();
        for (const auto id : offered) {
            auto& button = buttons.emplace_back(std::make_unique<LampButton>(theme, variant(id), "Send the lit changes to " + variant(id)));
            button->setTitle("Send to " + variant(id));
            button->onClick = [this, id] { aim(id, !aimed(id)); };
            addAndMakeVisible(*button);
        }
        resized();
        arrange();
    }
    // The device or the part of the mixer that was worked on last.
    static std::string area_of(const std::string& setting) {
        const auto kind = setting.substr(0, setting.find('/'));
        if (kind == "insert") return setting.substr(0, setting.find('/', 7));
        if (kind == "automation") { const auto slot = setting.substr(11, setting.find('/', 11) - 11); return slot == "0" ? setting : "insert/" + slot; }
        return kind == "instrument" ? kind : setting;
    }
    void suggest() {
        if (changes.empty() || !changes.front().steps) return;
        const auto channel = changes.front().channel;
        const auto area = area_of(changes.front().difference.setting);
        for (const auto& each : changes)
            if (each.steps && each.behind && each.channel == channel && area_of(each.difference.setting) == area)
                lit.insert({each.channel, each.difference.setting, std::nullopt});
    }
    void arrange() {
        for (std::size_t i = 0; i < buttons.size(); ++i) buttons[i]->setToggleState(aimed(offered[i]), juce::dontSendNotification);
        rows.clear();
        std::set<std::pair<std::uint64_t, std::string>> seen;
        for (const auto& change : changes) {
            const auto& setting = change.difference.setting;
            if (!seen.emplace(change.channel, setting).second) continue;
            Row row{change.channel, setting, {}, setting_name(change), value_text(change, change.difference.here), !change.steps, false};
            std::vector<Row> own;
            bool any = false;
            for (const auto& each : changes) {
                if (each.channel != change.channel || each.difference.setting != setting || !aimed(each.variant)) continue;
                any = true;
                if (each.behind) {
                    if (!std::exchange(row.reaches, true)) row.value = value_text(each, each.difference.there) + "  to  " + row.value;
                }
                else own.push_back({each.channel, setting, each.variant, variant(each.variant), value_text(each, each.difference.there), row.older, false});
            }
            if (!any) continue;
            rows.push_back(std::move(row));
            rows.insert(rows.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
        }
        std::size_t count = 0;
        try {
            for (const auto& command : chosen()) count += std::get<SendSoundSettings>(command).settings.size();
        } catch (const std::exception&) { count = 0; }
        send.setEnabled(count > 0);
        summary = rows.empty() ? juce::String() : count ? juce::String(static_cast<int>(count)) + (count == 1 ? " setting changes" : " settings change") + " in the lit versions"
                                                        : juce::String("Light what the other versions should get");
        list.updateContent();
        list.repaint();
        repaint();
    }
    bool main_lit(std::size_t index) const {
        const auto& row = rows[index];
        if (row.own || row.reaches) return lit.contains(key(row));
        bool all = false;
        for (auto i = index + 1; i < rows.size() && rows[i].own; ++i) { if (!lit.contains(key(rows[i]))) return false; all = true; }
        return all;
    }
    std::vector<Command> chosen() const {
        std::map<std::pair<std::uint64_t, std::uint64_t>, std::vector<std::string>> each; // By channel and version.
        for (const auto& change : changes) {
            if (!aimed(change.variant)) continue;
            const auto& setting = change.difference.setting;
            if (lit.contains({change.channel, setting, change.behind ? std::nullopt : std::optional(change.variant.value)}))
                each[{change.channel, change.variant.value}].push_back(setting);
        }
        std::vector<Command> commands;
        for (auto& [where, settings] : each) commands.push_back(SendSoundSettings{where.first, {where.second}, std::move(settings)});
        return commands;
    }

    // The insert of a change, from the version that has it.
    const Insert* insert_of(const SoundChange& change, SlotId slot, SoundContent& held) const {
        for (const auto id : {std::optional<VariantId>(), std::optional(change.variant)}) {
            const auto sound = std::ranges::find(project().sounds, change.channel, &SoundPart::channel);
            if (sound == project().sounds.end()) return nullptr;
            held = *sound_in_version(project(), change.channel, id.value_or(sound->active));
            const auto found = std::ranges::find(held.inserts, slot, &Insert::id);
            if (found != held.inserts.end()) return &*found;
        }
        return nullptr;
    }
    struct Named { juce::String owner, name; const ParameterDescriptor* descriptor{}; };
    Named describe(const SoundChange& change) const {
        const auto parts = juce::StringArray::fromTokens(juce::String::fromUTF8(change.difference.setting.c_str()), "/", "");
        const auto& kind = parts[0];
        const auto label = [](std::string_view words) { return juce::String::fromUTF8(words.data(), static_cast<int>(words.size())); };
        const auto rest = [&](int from) { return parts.joinIntoString("/", from).toStdString(); };
        if (kind == "gain") return {{}, "Volume"};
        if (kind == "pan") return {{}, "Pan"};
        if (kind == "polarity") return {{}, "Polarity"};
        if (kind == "output") return {{}, "Output"};
        if (kind == "effects-bypass") return {{}, "All effects bypassed"};
        if (kind == "insert-order") return {{}, "Order of the effects"};
        if (kind == "send") return {{}, "Send to " + channel_name(static_cast<std::uint64_t>(parts[1].getLargeIntValue()))};
        if (kind == "instrument") {
            const auto state_now = sound_of(project(), change.channel).instrument;
            const auto* provider = state.devices.resolve(state_now);
            const auto owner = provider ? label(provider->name) : juce::String("Instrument");
            if (parts.size() < 3) return {{}, "Instrument"};
            try { const auto& found = state.devices.parameter(state_now, rest(2)); return {owner, label(found.label), &found}; }
            catch (const Error&) { return {owner, parts[2]}; }
        }
        const SlotId slot{static_cast<std::uint64_t>(parts[1].getLargeIntValue())};
        SoundContent held;
        const auto* insert = slot.value ? insert_of(change, slot, held) : nullptr;
        juce::String owner = "Effect";
        if (insert) {
            const auto* provider = insert->state.type.empty() ? nullptr : state.devices.processor_effect(insert->state.type);
            owner = provider ? label(provider->name) : juce::String::fromUTF8((insert->state.type.empty() ? insert->type : insert->state.type).c_str());
        }
        const auto parameter = [&](const std::string& id) -> Named {
            if (insert) try { const auto& found = state.devices.effect_parameter(insert->state, id); return {owner, label(found.label), &found}; } catch (const Error&) {}
            return {owner, juce::String::fromUTF8(id.c_str())};
        };
        if (kind == "automation") {
            auto named = slot.value ? parameter(rest(2)) : Named{{}, parts[2] == "gain" ? juce::String("Volume") : juce::String("Pan")};
            named.name << " automation";
            named.descriptor = nullptr;
            return named;
        }
        if (parts.size() == 2) return {{}, owner};
        if (parts[2] == "bypass") return {owner, "Bypass"};
        if (parts[2] == "key") return {owner, "Key input"};
        if (parts[2] == "settings") return {owner, "Settings"};
        return parameter(rest(3));
    }
    juce::String setting_name(const SoundChange& change) const {
        const auto named = describe(change);
        juce::StringArray words;
        if (!place) words.add(channel_name(change.channel));
        if (named.owner.isNotEmpty()) words.add(named.owner);
        words.add(named.name);
        return words.joinIntoString("  /  ");
    }
    juce::String value_text(const SoundChange& change, const SettingValue& value) const {
        const auto& setting = change.difference.setting;
        const auto kind = setting.substr(0, setting.find('/'));
        if (std::holds_alternative<std::monostate>(value)) return kind == "insert" && setting.ends_with("/settings") ? "set in the plug-in" : "none";
        if (setting == "output" || setting.ends_with("/key")) {
            const auto id = std::get<std::int64_t>(value);
            return !id && setting != "output" ? juce::String("own sound") : channel_name(static_cast<std::uint64_t>(id));
        }
        if (const auto* text = std::get_if<std::string>(&value)) {
            if (setting == "insert-order") return "another order";
            if (setting == "instrument" || (kind == "insert" && setting.find('/', 7) == setting.npos)) {
                const auto* provider = setting == "instrument" ? state.devices.find(*text) : state.devices.processor_effect(*text);
                return provider ? juce::String::fromUTF8(std::string(provider->name).c_str()) : text->empty() ? juce::String("none") : juce::String::fromUTF8(text->c_str());
            }
            return setting.ends_with("/settings") ? juce::String("set in the plug-in") : juce::String::fromUTF8(text->c_str());
        }
        if (const auto named = describe(change); named.descriptor) {
            const auto held = std::visit([](const auto& item) -> ParameterValue {
                using T = std::decay_t<decltype(item)>;
                if constexpr (std::is_same_v<T, std::int64_t>) return static_cast<std::int32_t>(item);
                else if constexpr (std::is_same_v<T, bool> || std::is_same_v<T, double>) return item;
                else return false;
            }, value);
            return juce::String::fromUTF8(parameter_text(*named.descriptor, held).c_str());
        }
        if (const auto* on = std::get_if<bool>(&value)) return setting == "polarity" ? (*on ? "inverted" : "normal") : (*on ? "on" : "off");
        if (const auto* number = std::get_if<double>(&value)) return juce::String(*number, 2);
        const auto whole = std::get<std::int64_t>(value);
        if (setting == "pan") return whole ? juce::String(whole < 0 ? "L " : "R ") + juce::String(static_cast<double>(std::abs(whole)) / 10.0, 1) : juce::String("center");
        if (setting == "gain" || kind == "send") return juce::String(static_cast<double>(whole) / 100.0, 2) + " dB";
        return juce::String(whole);
    }

    int getNumRows() override { return static_cast<int>(rows.size()); }
    void paintListBoxItem(int index, juce::Graphics& g, int width, int height, bool selected) override {
        if (index < 0 || index >= getNumRows()) return;
        const auto at = static_cast<std::size_t>(index);
        const auto& row = rows[at];
        const auto& p = theme.colors;
        if (selected && list.hasKeyboardFocus(true)) {
            g.setColour(p.focus.withAlpha(0.2f));
            g.fillRoundedRectangle(0, 1, static_cast<float>(width), static_cast<float>(height) - 2, 3);
        }
        const bool on = main_lit(at);
        const auto light = row.own ? p.focus : p.accent; // Amber: this version gives up a value of its own.
        const auto lamp = juce::Rectangle<float>(9, 9).withCentre({row.own ? 38.0f : 14.0f, static_cast<float>(height) / 2});
        if (on) {
            g.setColour(light.withAlpha(0.3f));
            g.fillEllipse(lamp.expanded(3));
        }
        g.setColour(on ? light.brighter(0.3f) : p.panel);
        g.fillEllipse(lamp);
        g.setColour(p.line);
        g.drawEllipse(lamp, 1);
        auto area = juce::Rectangle<int>(width, height).withTrimmedLeft(row.own ? 52 : 28).withTrimmedRight(10);
        text(g, row.value, area.removeFromRight(210), row.own || row.older ? p.muted : p.ink, 12, false, juce::Justification::centredRight);
        text(g, row.own ? (on ? row.name + "  gives up its own value" : row.name + "  keeps its own value") : row.name, area, row.own || row.older ? p.muted : p.ink, row.own ? 12 : 13);
    }
    juce::String getNameForRow(int index) override {
        if (index < 0 || index >= getNumRows()) return {};
        const auto& row = rows[static_cast<std::size_t>(index)];
        return row.name + ", " + row.value + (row.own ? ", its own value" : "") + (main_lit(static_cast<std::size_t>(index)) ? ", chosen" : ", not chosen");
    }
    void listBoxItemClicked(int index, const juce::MouseEvent&) override { if (index >= 0) toggle(static_cast<std::size_t>(index)); }
    void returnKeyPressed(int index) override { if (index >= 0) toggle(static_cast<std::size_t>(index)); }
};

} // namespace kj::ui
