#pragma once

#include "../components/LampButton.hpp"
#include "../inspector/DeviceControl.hpp"

#include <functional>
#include <memory>
#include <vector>

namespace kj::ui {

// One page of the Settings window. A page reads its values from their owner and never keeps a copy, so that the
// window, the menus and the toolbar cannot disagree.
class SettingsSection : public juce::Component {
public:
    // A setting that the search finds by its name or by the other words. The first control takes the focus.
    struct Entry { juce::String name, words; std::vector<juce::Component*> controls; };

    SettingsSection(Theme& appearance, const juce::String& name) : theme(appearance), back(appearance) {
        setName(name);
        setTitle(name + " settings");
        addAndMakeVisible(back);
    }

    // Called about 30 times a second while the page is open. It must change nothing when the values are the same.
    virtual void sync() {}
    // Returns only this page to its defaults.
    virtual void restore() {}
    // The page was opened.
    virtual void shown() {}
    virtual void apply_theme() { repaint(); }

    std::vector<Entry> entries;
    int preferred_height{300};
    bool restorable{true};

protected:
    using Bank = std::vector<std::unique_ptr<LampButton>>;
    struct Choice { const char *label, *help; };

    void fill(Bank& bank, std::initializer_list<Choice> choices, std::function<void(int)> pick) {
        for (const auto& [label, help] : choices) {
            auto& button = *bank.emplace_back(std::make_unique<LampButton>(theme, label, help));
            button.onClick = [this, pick, index = static_cast<int>(bank.size()) - 1] {
                pick(index);
                sync();
            };
            back.addAndMakeVisible(button);
        }
    }
    static void light(Bank& bank, int chosen) {
        for (std::size_t i = 0; i < bank.size(); ++i)
            bank[i]->setToggleState(static_cast<int>(i) == chosen, juce::dontSendNotification);
    }
    static std::vector<juce::Component*> controls(const Bank& bank) {
        std::vector<juce::Component*> result;
        for (const auto& button : bank) result.push_back(button.get());
        return result;
    }
    static void row(juce::Rectangle<int> bounds, Bank& bank, int width) {
        for (auto& button : bank) {
            button->setBounds(bounds.removeFromLeft(width));
            bounds.removeFromLeft(4);
        }
    }
    // Starts a titled panel and returns the space inside it.
    juce::Rectangle<int> panel(juce::Rectangle<int> bounds, const char* title) {
        back.panels.push_back({bounds, title});
        return bounds.withTrimmedTop(ControlPanels::header).reduced(12, 11);
    }

    static constexpr int gap = 8;
    Theme& theme;
    ControlPanels back;
};

// An LED switch with its name and one line of help beside it. The text switches it too.
class SettingsSwitch final : public juce::Component {
public:
    SettingsSwitch(Theme& appearance, const juce::String& name, const juce::String& help)
        : lamp(appearance), theme(appearance), hint(help) {
        setName(name);
        lamp.setTitle(name);
        lamp.setDescription(help);
        addAndMakeVisible(lamp);
    }
    void resized() override { lamp.setBounds(getLocalBounds().removeFromLeft(34)); }
    void paint(juce::Graphics& g) override {
        auto area = getLocalBounds().withTrimmedLeft(42);
        text(g, getName(), area.removeFromTop(getHeight() / 2), theme.colors.ink, 13, true, juce::Justification::bottomLeft);
        text(g, hint, area, theme.colors.muted, 12, false, juce::Justification::topLeft);
    }
    void mouseUp(const juce::MouseEvent& event) override {
        if (getLocalBounds().contains(event.getPosition())) lamp.setToggleState(!lamp.getToggleState(), juce::sendNotificationSync);
    }
    LedToggle lamp;

private:
    Theme& theme;
    juce::String hint;
};

class AppearanceSettings final : public SettingsSection {
public:
    struct Link {
        std::function<bool()> dark;
        std::function<int()> layout; // 1 Producer, 2 Sound Engineer, 0 when no preset was chosen.
        std::function<void(bool)> set_dark;
        std::function<void(int)> set_layout;
        std::function<void()> restore;
    };

    AppearanceSettings(Theme& appearance, Link owner) : SettingsSection(appearance, "Appearance"), link(std::move(owner)) {
        fill(themes, {{"DARK", "Light text on dark panels"}, {"LIGHT", "Dark text on light panels"}},
             [this](int index) { link.set_dark(index == 0); });
        fill(layouts, {{"PRODUCER", "Patterns, Channel Rack and Piano Roll"},
                       {"SOUND ENGINEER", "Audio assets, arrangement and a docked mixer"}},
             [this](int index) { link.set_layout(index + 1); });
        entries = {{"Theme", "dark light colour color look", controls(themes)},
                   {"Workspace layout", "producer sound engineer mixer panels default view", controls(layouts)}};
        preferred_height = 74 + gap + 98;
        sync();
    }
    void sync() override {
        light(themes, link.dark() ? 0 : 1);
        light(layouts, link.layout() - 1);
    }
    void restore() override { link.restore(); }
    void resized() override {
        back.setBounds(getLocalBounds());
        back.panels.clear();
        auto area = getLocalBounds();
        row(panel(area.removeFromTop(74), "Theme").removeFromTop(29), themes, 110);
        area.removeFromTop(gap);
        auto inner = panel(area.removeFromTop(98), "Workspace Layout");
        row(inner.removeFromTop(29), layouts, 150);
        note = inner.withTrimmedTop(4);
    }
    void paintOverChildren(juce::Graphics& g) override {
        text(g, "Arranges the panels now. KJ opens them again the way you leave them.", note, theme.colors.muted, 12);
    }

private:
    Link link;
    Bank themes, layouts;
    juce::Rectangle<int> note;
};

class EditingSettings final : public SettingsSection {
public:
    struct Link {
        std::function<int()> snap; // The identifiers of the Snap menu in the toolbar.
        std::function<bool()> typing, previews;
        std::function<void(int)> set_snap;
        std::function<void(bool)> set_typing, set_previews;
        std::function<void()> restore;
    };

    EditingSettings(Theme& appearance, Link owner)
        : SettingsSection(appearance, "Editing"), link(std::move(owner)),
          typing(appearance, "Instrument mode", "The computer keyboard plays the selected track, anywhere in KJ (Ctrl+K). Off when KJ starts"),
          previews(appearance, "Previews follow automation", "Note and sample previews use the volume automation at the playhead") {
        fill(snaps, {{"1/16", "Sixteenth notes"}, {"1/8", "Eighth notes"}, {"1/4", "Quarter notes"}, {"BAR", "Whole bars"},
                     {"1/16T", "Sixteenth-note triplets"}, {"1/8T", "Eighth-note triplets"}, {"OFF", "Free positions"}},
             [this](int index) { link.set_snap(snap_ids[static_cast<std::size_t>(index)]); });
        typing.lamp.onClick = [this] { link.set_typing(typing.lamp.getToggleState()); sync(); };
        previews.lamp.onClick = [this] { link.set_previews(previews.lamp.getToggleState()); sync(); };
        back.addAndMakeVisible(typing);
        back.addAndMakeVisible(previews);
        entries = {{"Snap to grid", "resolution bar triplet off quantize default", controls(snaps)},
                   {typing.getName(), "typing computer keyboard piano keys notes midi", {&typing.lamp}},
                   {previews.getName(), "audition listen volume", {&previews.lamp}}};
        preferred_height = 74 + gap + 134;
        sync();
    }
    void sync() override {
        light(snaps, static_cast<int>(std::ranges::find(snap_ids, link.snap()) - snap_ids.begin()));
        typing.lamp.setToggleState(link.typing(), juce::dontSendNotification);
        previews.lamp.setToggleState(link.previews(), juce::dontSendNotification);
    }
    void restore() override { link.restore(); }
    void resized() override {
        back.setBounds(getLocalBounds());
        back.panels.clear();
        auto area = getLocalBounds();
        auto grid = panel(area.removeFromTop(74), "Snap to Grid").removeFromTop(29);
        row(grid, snaps, (grid.getWidth() - 24) / 7);
        area.removeFromTop(gap);
        auto inner = panel(area.removeFromTop(134), "Keyboard and Previews");
        typing.setBounds(inner.removeFromTop(38));
        inner.removeFromTop(8);
        previews.setBounds(inner.removeFromTop(38));
    }

private:
    static constexpr std::array snap_ids{1, 2, 3, 4, 6, 7, 5};
    Link link;
    Bank snaps;
    SettingsSwitch typing, previews;
};

// What KJ opens when it starts. PERSIST-002: how often KJ keeps a recovery copy of unsaved work. ADR-094: where new
// projects of an agent go.
class ProjectSettings final : public SettingsSection {
public:
    struct Link {
        std::function<bool()> last; // KJ starts with the project used last.
        std::function<void(bool)> set_last;
        std::function<int()> minutes; // Zero is off.
        std::function<void(int)> set_minutes;
        std::function<juce::String()> folder;
        std::function<void()> choose_folder;
        std::function<void()> restore;
    };

    ProjectSettings(Theme& appearance, Link owner) : SettingsSection(appearance, "Projects"), link(std::move(owner)) {
        fill(starts, {{"NEW PROJECT", "KJ starts with an empty project"}, {"LAST PROJECT", "KJ starts with the project you used last"}},
             [this](int index) { link.set_last(index == 1); });
        fill(intervals, {{"OFF", "Keeps no recovery copies"}, {"1 MIN", "One minute after a change"}, {"2 MIN", "Two minutes after a change"},
                         {"5 MIN", "Five minutes after a change"}, {"10 MIN", "Ten minutes after a change"}},
             [this](int index) { link.set_minutes(choices[static_cast<std::size_t>(index)]); });
        entries = {{"At startup", "start launch open last recent new empty project", controls(starts)},
                   {"Autosave", "saving recovery crash copy interval minutes backup unsaved", controls(intervals)},
                   {"Projects folder", "new project agent save export location directory documents", {&choose}}};
        choose.onClick = [this] { link.choose_folder(); };
        back.addAndMakeVisible(choose);
        preferred_height = 98 + gap + 134 + gap + 116;
        sync();
    }
    void sync() override {
        light(starts, link.last() ? 1 : 0);
        light(intervals, static_cast<int>(std::ranges::find(choices, link.minutes()) - choices.begin()));
        if (const auto now = link.folder(); now != folder) {
            folder = now;
            repaint();
        }
    }
    void restore() override { link.restore(); }
    void resized() override {
        back.setBounds(getLocalBounds());
        back.panels.clear();
        auto area = getLocalBounds();
        auto inner = panel(area.removeFromTop(98), "At Startup");
        row(inner.removeFromTop(29), starts, 140);
        start_note = inner.withTrimmedTop(4);
        area.removeFromTop(gap);
        inner = panel(area.removeFromTop(134), "Autosave");
        row(inner.removeFromTop(29), intervals, 84);
        note = inner.withTrimmedTop(6);
        area.removeFromTop(gap);
        inner = panel(area.removeFromTop(116), "Projects Folder");
        auto line = inner.removeFromTop(29);
        choose.setBounds(line.removeFromRight(130));
        folder_text = line.withTrimmedRight(8);
        folder_note = inner.withTrimmedTop(6);
    }
    void paintOverChildren(juce::Graphics& g) override {
        text(g, "A project that you open from its file always comes first.", start_note, theme.colors.muted, 12);
        auto lines = note;
        for (const auto* line : {"Keeps a recovery copy of unsaved work, so a crash costs a few minutes at most.",
                                 "Your project file changes only when you save. KJ offers the copy at the next start.",
                                 "Changes still open in a plug-in's own window are not in the copy."})
            text(g, line, lines.removeFromTop(18), theme.colors.muted, 12);
        text(g, folder, folder_text, theme.colors.ink, 13);
        lines = folder_note;
        for (const auto* line : {"When an agent saves or exports a project that was never saved, KJ creates a folder",
                                 "for that project here, and asks you first. Saved projects keep their own folder."})
            text(g, line, lines.removeFromTop(18), theme.colors.muted, 12);
    }

private:
    static constexpr std::array choices{0, 1, 2, 5, 10};
    Link link;
    Bank starts, intervals;
    juce::TextButton choose{"Choose Folder..."};
    juce::String folder;
    juce::Rectangle<int> start_note, note, folder_text, folder_note;
};

// Access of local agents to KJ, and the alerts for their requests. Only the musician reaches these controls: no
// operation or live method changes them.
class AgentSettings final : public SettingsSection {
public:
    struct Client {
        juce::String name, permissions;
        bool operator==(const Client&) const = default;
    };
    struct Link {
        std::function<bool()> access, at_start, alerts;
        std::function<juce::String()> delivery; // What the system did with the last alert.
        std::function<std::vector<Client>()> clients;
        std::function<void(bool)> set_access, set_at_start, set_alerts;
        std::function<void()> revoke;
        std::function<void()> restore;
    };

    AgentSettings(Theme& appearance, Link owner)
        : SettingsSection(appearance, "Agents"), link(std::move(owner)),
          access(appearance, "Local access", "Agents on this computer can ask to connect to the open project"),
          at_start(appearance, "Local access when KJ starts", "Turns local access on at each start. You still answer every connection request"),
          alerts(appearance, "System notifications", "Windows tells you about a request while KJ is behind other windows") {
        access.lamp.onClick = [this] { link.set_access(access.lamp.getToggleState()); sync(); };
        at_start.lamp.onClick = [this] { link.set_at_start(at_start.lamp.getToggleState()); sync(); };
        alerts.lamp.onClick = [this] { link.set_alerts(alerts.lamp.getToggleState()); sync(); };
        revoke.onClick = [this] { link.revoke(); sync(); };
        revoke.setTooltip("Disconnects every client. Each one must ask you again");
        for (auto* child : std::initializer_list<juce::Component*>{&access, &at_start, &alerts, &revoke}) back.addAndMakeVisible(child);
        entries = {{access.getName(), "agent mcp session enable disable connection", {&access.lamp}},
                   {at_start.getName(), "agent mcp session startup launch enable automatic", {&at_start.lamp}},
                   {"Connected clients", "agent mcp authorized revoke disconnect permissions", {&revoke}},
                   {alerts.getName(), "windows alert toast request message", {&alerts.lamp}}};
        sync();
        arrange();
    }
    void sync() override {
        access.lamp.setToggleState(link.access(), juce::dontSendNotification);
        at_start.lamp.setToggleState(link.at_start(), juce::dontSendNotification);
        alerts.lamp.setToggleState(link.alerts(), juce::dontSendNotification);
        if (auto now = link.clients(); now != clients) {
            clients = std::move(now);
            arrange();
        }
        if (auto now = link.delivery(); now != delivery) {
            delivery = std::move(now);
            repaint();
        }
    }
    void restore() override { link.restore(); }
    void resized() override {
        back.setBounds(getLocalBounds());
        back.panels.clear();
        auto area = getLocalBounds();
        auto inner = panel(area.removeFromTop(134), "Local Access");
        access.setBounds(inner.removeFromTop(38));
        inner.removeFromTop(8);
        at_start.setBounds(inner.removeFromTop(38));
        area.removeFromTop(gap);
        inner = panel(area.removeFromTop(clients_height()), "Connected Clients");
        revoke.setBounds(inner.removeFromBottom(29).removeFromLeft(130));
        list = inner;
        area.removeFromTop(gap);
        inner = panel(area.removeFromTop(112), "Notifications");
        alerts.setBounds(inner.removeFromTop(38));
        delivery_text = inner.withTrimmedTop(6).withTrimmedLeft(42).removeFromTop(18);
    }
    void paintOverChildren(juce::Graphics& g) override {
        auto lines = list;
        if (clients.empty()) text(g, "No client is connected.", lines.removeFromTop(18), theme.colors.muted, 12);
        for (const auto& client : clients) {
            auto line = lines.removeFromTop(client_height);
            text(g, client.name, line.removeFromTop(18), theme.colors.ink, 13, true);
            text(g, client.permissions, line.removeFromTop(16), theme.colors.muted, 12);
        }
        text(g, delivery, delivery_text, theme.colors.muted, 12);
    }

private:
    static constexpr int client_height = 40;
    int clients_height() const {
        return ControlPanels::header + 22 + (clients.empty() ? 24 : static_cast<int>(clients.size()) * client_height) + 29;
    }
    void arrange() {
        revoke.setEnabled(!clients.empty());
        preferred_height = 134 + gap + clients_height() + gap + 112;
        resized();
        repaint();
    }

    Link link;
    SettingsSwitch access, at_start, alerts;
    juce::TextButton revoke{"Revoke All"};
    std::vector<Client> clients;
    juce::String delivery;
    juce::Rectangle<int> list, delivery_text;
};

// The sections on the left, the open one on the right, and a search that lists single settings by name.
class SettingsPanel final : public juce::Component, private juce::ListBoxModel {
public:
    static constexpr int panel_width = 800, panel_height = 610, least_width = 780, least_height = 260;

    SettingsPanel(Theme& appearance, std::vector<std::unique_ptr<SettingsSection>> pages)
        : theme(appearance), sections(std::move(pages)) {
        setTitle("Settings");
        search.setTitle("Search settings");
        search.setInputRestrictions(60);
        search.setJustification(juce::Justification::centredLeft);
        search.onTextChange = [this] { find(); };
        search.onReturnKey = [this] { 
            if (found.empty()) return;
            const auto index = std::max(0, list.getSelectedRow());
            list.selectRow(index);
            choose(index, true);
        };
        search.onEscapeKey = [this] {
            if (search.isEmpty()) { if (close) close(); }
            else { search.clear(); find(); }
        };
        list.setTitle("Settings sections");
        list.setRowHeight(36);
        list.setWantsKeyboardFocus(true);
        for (auto& section : sections) section->addChildComponent(section_marker(*section));
        view.setScrollBarsShown(true, false);
        restore.setTooltip("Returns only this section to its defaults");
        restore.onClick = [this] {
            open->restore();
            open->sync();
        };
        for (auto* child : std::initializer_list<juce::Component*>{&search, &list, &view, &restore}) addAndMakeVisible(child);
        open = sections.front().get();
        find();
        setSize(panel_width, panel_height);
        apply_theme();
    }
    ~SettingsPanel() override { view.setViewedComponent(nullptr, false); }

    std::function<void()> close;
    std::function<void(const juce::String&)> opened; // The name of the section that is open now.

    // Opens a section by name, or the first one.
    void show(const juce::String& name) {
        search.clear();
        find();
        const auto match = std::ranges::find_if(sections, [&](const auto& section) { return section->getName() == name; });
        const auto index = match == sections.end() ? 0 : static_cast<int>(match - sections.begin());
        list.selectRow(index);
        display(*sections[static_cast<std::size_t>(index)]);
    }
    SettingsSection& current() const { return *open; }
    void sync() { open->sync(); if (open->getHeight() != open->preferred_height) resized(); }

    void apply_theme() {
        search.applyColourToAllText(theme.colors.ink);
        search.setTextToShowWhenEmpty("Search settings", theme.colors.muted);
        for (auto& section : sections) section->apply_theme();
        repaint();
    }
    void resized() override {
        auto area = getLocalBounds().reduced(12);
        auto side = area.removeFromLeft(190);
        search.setBounds(side.removeFromTop(29));
        side.removeFromTop(8);
        list.setBounds(side);
        area.removeFromLeft(12);
        auto footer = area.removeFromBottom(30);
        restore.setBounds(footer.removeFromRight(150));
        area.removeFromBottom(10);
        view.setBounds(area);
        fit();
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        if (found.empty())
            text(g, "No setting matches", list.getBounds().withHeight(36).reduced(8, 0), theme.colors.muted, 12);
    }

private:
    struct Row { SettingsSection* section; int entry; }; // Entry -1 is the section itself.

    // Frames the setting that the search found.
    struct Marker final : juce::Component {
        explicit Marker(Theme& appearance) : theme(appearance) { setInterceptsMouseClicks(false, false); }
        void paint(juce::Graphics& g) override {
            g.setColour(theme.colors.focus);
            g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(1), 5, 2);
        }
        Theme& theme;
    };
    juce::Component& section_marker(SettingsSection&) {
        return *markers.emplace_back(std::make_unique<Marker>(theme));
    }

    void find() {
        const auto words = juce::StringArray::fromTokens(search.getText().toLowerCase(), true);
        found.clear();
        for (auto& section : sections) {
            if (search.getText().trim().isEmpty()) {
                found.push_back({section.get(), -1});
                continue;
            }
            for (std::size_t i = 0; i < section->entries.size(); ++i) {
                const auto& entry = section->entries[i];
                const auto all = (entry.name + " " + entry.words + " " + section->getName()).toLowerCase();
                if (std::ranges::all_of(words, [&](const auto& word) { return all.contains(word); }))
                    found.push_back({section.get(), static_cast<int>(i)});
            }
        }
        updating = true;
        list.updateContent();
        list.deselectAllRows();
        const auto now = std::ranges::find_if(found, [this](const Row& row) { return row.entry < 0 && row.section == open; });
        if (now != found.end()) list.selectRow(static_cast<int>(now - found.begin()));
        updating = false;
        mark({});
        list.repaint();
        repaint();
    }

    void choose(int index, bool focus) {
        if (index < 0 || index >= getNumRows()) return;
        const auto row = found[static_cast<std::size_t>(index)];
        display(*row.section);
        if (row.entry < 0) return;
        const auto& controls = row.section->entries[static_cast<std::size_t>(row.entry)].controls;
        juce::Rectangle<int> area;
        for (juce::Component* control : controls) {
            if (auto* labelled = control->findParentComponentOfClass<SettingsSwitch>()) control = labelled;
            area = area.getUnion(row.section->getLocalArea(control, control->getLocalBounds()));
        }
        mark(area.expanded(5));
        view.setViewPosition(0, std::max(0, area.getY() - 40));
        if (!focus) return;
        // A bank gives the focus to its lit lamp.
        juce::Component* target = nullptr;
        for (auto* control : controls) {
            const auto* button = dynamic_cast<juce::Button*>(control);
            if (control->isEnabled() && (!target || (button && button->getToggleState()))) target = control;
        }
        if (target && target->isShowing()) target->grabKeyboardFocus();
    }

    void mark(juce::Rectangle<int> area) {
        for (std::size_t i = 0; i < sections.size(); ++i) {
            const bool here = sections[i].get() == open && !area.isEmpty();
            markers[i]->setVisible(here);
            if (here) {
                markers[i]->setBounds(area);
                markers[i]->toFront(false);
            }
        }
    }

    void display(SettingsSection& section) {
        const bool fresh = view.getViewedComponent() != &section;
        open = &section;
        mark({});
        if (!fresh) return;
        view.setViewedComponent(open, false);
        view.setViewPosition(0, 0);
        fit();
        restore.setVisible(open->restorable);
        restore.setTitle("Restore the defaults of " + open->getName());
        open->shown();
        open->sync();
        if (opened) opened(open->getName());
    }

    void fit() {
        if (!view.getViewedComponent()) return;
        const bool scrolls = open->preferred_height > view.getHeight();
        open->setSize(view.getWidth() - (scrolls ? view.getScrollBarThickness() + 4 : 0), open->preferred_height);
    }

    int getNumRows() override { return static_cast<int>(found.size()); }
    juce::String getNameForRow(int index) override {
        if (index < 0 || index >= getNumRows()) return {};
        const auto& row = found[static_cast<std::size_t>(index)];
        return row.entry < 0 ? row.section->getName()
                             : row.section->entries[static_cast<std::size_t>(row.entry)].name + ", " + row.section->getName();
    }
    void paintListBoxItem(int index, juce::Graphics& g, int width, int height, bool selected) override {
        if (index < 0 || index >= getNumRows()) return;
        const auto& row = found[static_cast<std::size_t>(index)];
        const auto& p = theme.colors;
        const auto area = juce::Rectangle<int>(width, height).reduced(3, 2);
        if (selected) {
            g.setColour(p.grid);
            g.fillRoundedRectangle(area.toFloat(), 4);
            if (list.hasKeyboardFocus(true)) {
                g.setColour(p.focus);
                g.drawRoundedRectangle(area.toFloat().reduced(0.5f), 4, 1);
            }
        }
        g.setColour(selected ? p.accent : p.backdrop);
        g.fillEllipse(juce::Rectangle<float>(7, 7).withCentre({static_cast<float>(area.getX()) + 12, static_cast<float>(area.getCentreY())}));
        auto words = area.withTrimmedLeft(25).withTrimmedRight(4);
        if (row.entry < 0) {
            text(g, row.section->getName(), words, p.ink, 13, true);
            return;
        }
        text(g, row.section->entries[static_cast<std::size_t>(row.entry)].name, words.removeFromTop(17), p.ink, 12, true);
        text(g, row.section->getName(), words, p.muted, 11);
    }
    void selectedRowsChanged(int index) override { if (!updating) choose(index, false); }
    void listBoxItemClicked(int index, const juce::MouseEvent&) override { choose(index, true); }
    void returnKeyPressed(int index) override { choose(index, true); }

    Theme& theme;
    std::vector<std::unique_ptr<Marker>> markers;
    std::vector<std::unique_ptr<SettingsSection>> sections;
    SettingsSection* open{};
    std::vector<Row> found;
    bool updating{};
    juce::TextEditor search;
    juce::ListBox list{"Settings sections", this};
    juce::Viewport view;
    juce::TextButton restore{"Restore Defaults"};
    juce::TooltipWindow tips{this};
};

} // namespace kj::ui
