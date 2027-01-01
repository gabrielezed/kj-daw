#pragma once

#include "../core/WorkspaceState.hpp"
#include "../theme/Theme.hpp"

#include <functional>

namespace kj::ui {

// HISTORY-001: checkpoints of the current variant, newest first, with the controls that create, open and
// organise versions. The workspace performs every action; this panel only shows the stored history.
class VersionsPanel final : public juce::Component, private juce::ListBoxModel {
public:
    explicit VersionsPanel(Theme& appearance) : theme(appearance) {
        setTitle("Project versions");
        variant.setTitle("Current variant");
        variant.onChange = [this] {
            const auto index = variant.getSelectedItemIndex();
            if (index < 0 || static_cast<std::size_t>(index) >= history.variants.size()) return;
            const auto& chosen = history.variants[static_cast<std::size_t>(index)].name;
            if (chosen != history.current && select_variant) select_variant(chosen);
        };
        name.setTitle("Checkpoint or variant name");
        name.setTextToShowWhenEmpty("Name for a checkpoint or variant", theme.colors.muted);
        name.setInputRestrictions(static_cast<int>(max_version_name_bytes));
        name.onReturnKey = [this] { checkpoint(); };
        list.setModel(this);
        list.setTitle("Checkpoints of this variant, newest first");
        list.setRowHeight(40);
        save.setTooltip("Store the current project as a checkpoint of this variant");
        save.onClick = [this] { checkpoint(); };
        open.setTooltip("Open the selected moment. KJ keeps the current state first.");
        open.onClick = [this] { if (const auto* item = selected(); item && open_version) open_version(item->id); };
        branch.setTooltip("Keep the current state as a new variant, starting from the version that is open");
        branch.onClick = [this] {
            if (const auto text = typed(); !text.empty() && new_variant) new_variant(text, {});
        };
        rename.onClick = [this] {
            if (const auto text = typed(); !text.empty() && rename_variant) rename_variant(history.current, text);
        };
        remove.onClick = [this] { if (remove_variant) remove_variant(history.current); };
        for (auto* component : std::initializer_list<juce::Component*>{&variant, &name, &list, &save, &open, &branch, &rename, &remove})
            addAndMakeVisible(component);
        setSize(460, 420);
    }
    ~VersionsPanel() override { list.setModel(nullptr); }

    std::function<void(const std::string&)> save_checkpoint, open_version, select_variant, remove_variant;
    std::function<void(const std::string&, const std::string&)> new_variant, rename_variant;

    // The place of a row that is not stored yet, from the ID that the panel gives it.
    static std::optional<std::size_t> waiting_place(const std::string& id) {
        if (!id.starts_with("waiting ")) return {};
        return static_cast<std::size_t>(std::stoul(id.substr(8)));
    }
    void show(VersionHistory value, const std::vector<WorkspaceState::WaitingMoment>& waiting = {}) {
        history = std::move(value);
        variant.clear(juce::dontSendNotification);
        int id = 1;
        for (const auto& item : history.variants) variant.addItem(juce::String(item.name), id++);
        const auto current = std::ranges::find(history.variants, history.current, &Variant::name);
        if (current != history.variants.end())
            variant.setSelectedItemIndex(static_cast<int>(current - history.variants.begin()), juce::dontSendNotification);
        line = moments_of(history, history.current);
        for (std::size_t i = 0; i < waiting.size(); ++i)
            line.insert(line.begin(), Checkpoint{"waiting " + std::to_string(i), {}, {}, waiting[i].name, "KJ", waiting[i].created, waiting[i].why});
        head = current == history.variants.end() ? std::string{} : current->head;
        list.updateContent();
        list.selectRow(line.empty() ? -1 : 0);
        remove.setEnabled(history.variants.size() > 1);
        rename.setEnabled(!history.variants.empty());
        open.setEnabled(!line.empty());
        repaint();
    }
    void clear_name() { name.clear(); }
    std::size_t visible_checkpoints() const { return line.size(); }
    const Checkpoint* selected() const {
        const auto row = list.getSelectedRow();
        return row >= 0 && static_cast<std::size_t>(row) < line.size() ? &line[static_cast<std::size_t>(row)] : nullptr;
    }
    void select(std::size_t row) { list.selectRow(static_cast<int>(row)); }
    void type(const juce::String& text) { name.setText(text, false); }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, "VARIANT", {12, 8, 80, 24}, theme.colors.muted, 11, true);
        if (line.empty())
            text(g, history.variants.empty() ? "No checkpoints yet. Name one and press Save Checkpoint."
                                              : "This variant has no checkpoints yet.",
                 list.getBounds().reduced(8, 0).withHeight(30), theme.colors.muted, 12);
    }
    void resized() override {
        auto area = getLocalBounds().reduced(12, 8);
        auto top = area.removeFromTop(26);
        top.removeFromLeft(70);
        remove.setBounds(top.removeFromRight(70));
        top.removeFromRight(4);
        rename.setBounds(top.removeFromRight(70));
        top.removeFromRight(6);
        variant.setBounds(top);
        area.removeFromTop(8);
        auto entry = area.removeFromTop(26);
        branch.setBounds(entry.removeFromRight(96));
        entry.removeFromRight(4);
        save.setBounds(entry.removeFromRight(118));
        entry.removeFromRight(6);
        name.setBounds(entry);
        area.removeFromTop(8);
        open.setBounds(area.removeFromBottom(28).removeFromRight(130));
        area.removeFromBottom(8);
        list.setBounds(area);
    }

private:
    Theme& theme;
    VersionHistory history;
    std::vector<Checkpoint> line;
    std::string head;
    juce::ComboBox variant;
    juce::TextEditor name;
    juce::ListBox list;
    juce::TextButton save{"Save Checkpoint"}, open{"Open Version"}, branch{"New Variant"}, rename{"Rename"}, remove{"Remove"};

    std::string typed() const { return name.getText().trim().toStdString(); }
    void checkpoint() {
        if (const auto text = typed(); !text.empty() && save_checkpoint) save_checkpoint(text);
    }

    int getNumRows() override { return static_cast<int>(line.size()); }
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected_row) override {
        if (row < 0 || static_cast<std::size_t>(row) >= line.size()) return;
        const auto& item = line[static_cast<std::size_t>(row)];
        g.fillAll(selected_row ? theme.colors.accent.withAlpha(0.18f) : row % 2 ? theme.colors.alternate : theme.colors.well);
        text(g, juce::String::fromUTF8(item.name.c_str()) + (item.id == head ? "  (latest)" : ""), {10, 3, width - 20, 18}, theme.colors.ink, 13, true);
        const auto when = juce::Time(item.created).formatted("%Y-%m-%d %H:%M");
        text(g, item.moment != Moment::none ? when + (waiting_place(item.id) ? "  /  Not saved yet" : "  /  Kept by KJ")
                                            : when + "  /  " + juce::String::fromUTF8(item.author.c_str()) + "  /  " + juce::String(item.id.substr(0, 8)),
             {10, 21, width - 20, 16}, theme.colors.muted, 11);
        g.setColour(theme.colors.line);
        g.drawHorizontalLine(height - 1, 0, static_cast<float>(width));
    }
    void returnKeyPressed(int row) override { open_row(row); }
    void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override { open_row(row); }
    void open_row(int row) {
        if (row >= 0 && static_cast<std::size_t>(row) < line.size() && open_version) open_version(line[static_cast<std::size_t>(row)].id);
    }
};

} // namespace kj::ui
