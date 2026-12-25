#pragma once

#include "../core/Paths.hpp"
#include "../theme/Theme.hpp"

#include <kj/autosave.hpp>

#include <functional>

namespace kj::ui {

// PERSIST-002: unsaved work of a KJ that ended without closing its project, newest first. The workspace performs every
// action. Closing the panel decides nothing, and KJ offers the list again at the next start.
class RecoveryPanel final : public juce::Component, private juce::ListBoxModel {
public:
    explicit RecoveryPanel(Theme& appearance) : theme(appearance) {
        setTitle("Recover unsaved work");
        list.setModel(this);
        list.setTitle("Unsaved work, newest first");
        list.setRowHeight(58);
        open.setTooltip("Open the recovered project. Your file does not change until you save.");
        open.onClick = [this] { act(open_copy); };
        save.setTooltip("Save the recovered project as a new file and leave the open project as it is");
        save.onClick = [this] { act(save_copy); };
        remove.setTooltip("Give up this unsaved work and keep the project as it was last saved");
        remove.onClick = [this] { act(delete_copy); };
        later.setTooltip("Decide later. The list stays in the File menu.");
        later.onClick = [this] { if (close) close(); };
        for (auto* component : std::initializer_list<juce::Component*>{&list, &open, &save, &remove, &later}) addAndMakeVisible(component);
        setSize(640, 340);
    }
    ~RecoveryPanel() override { list.setModel(nullptr); }

    std::function<void(const AutosaveInfo&)> open_copy, save_copy, delete_copy;
    std::function<void()> close;

    void show(std::vector<AutosaveInfo> value) {
        copies = std::move(value);
        list.updateContent();
        list.selectRow(copies.empty() ? -1 : 0);
        for (auto* button : {&open, &save, &remove}) button->setEnabled(!copies.empty());
        list.repaint();
        repaint();
    }
    std::size_t count() const { return copies.size(); }
    const AutosaveInfo* selected() const {
        const auto row = list.getSelectedRow();
        return row >= 0 && static_cast<std::size_t>(row) < copies.size() ? &copies[static_cast<std::size_t>(row)] : nullptr;
    }

    static juce::String label(const AutosaveInfo& copy) { return juce::String::fromUTF8(copy.source.name.c_str()); }
    static juce::String when(const AutosaveInfo& copy) {
        const auto age = juce::Time::getCurrentTime() - juce::Time(copy.created);
        return juce::Time(copy.created).formatted("%Y-%m-%d %H:%M") + "  /  " +
            (age.inMinutes() < 1 ? juce::String("just now") : age.getApproximateDescription() + " ago");
    }
    static juce::String place(const AutosaveInfo& copy) {
        if (copy.source.project.empty()) return "Never saved to a file";
        const auto path = juce_path(copy.source.project).getFullPathName();
        return copy.project_changed ? "The file was changed or moved after this copy  /  " + path : path;
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, "KJ ended before this work was saved. Nothing changes until you choose.", {12, 8, getWidth() - 24, 24}, theme.colors.ink, 13);
    }
    void paintOverChildren(juce::Graphics& g) override {
        if (copies.empty()) text(g, "There is no unsaved work to recover.", list.getBounds().reduced(10, 0).withHeight(40), theme.colors.muted, 12);
    }
    void resized() override {
        auto area = getLocalBounds().reduced(12, 8);
        area.removeFromTop(28);
        auto buttons = area.removeFromBottom(30);
        area.removeFromBottom(8);
        list.setBounds(area);
        open.setBounds(buttons.removeFromRight(90));
        buttons.removeFromRight(6);
        save.setBounds(buttons.removeFromRight(150));
        buttons.removeFromRight(6);
        later.setBounds(buttons.removeFromRight(80));
        remove.setBounds(buttons.removeFromLeft(130));
    }

private:
    void act(const std::function<void(const AutosaveInfo&)>& action) {
        if (const auto* chosen = selected(); chosen && action) action(AutosaveInfo(*chosen));
    }
    int getNumRows() override { return static_cast<int>(copies.size()); }
    juce::String getNameForRow(int row) override {
        if (row < 0 || row >= getNumRows()) return {};
        const auto& copy = copies[static_cast<std::size_t>(row)];
        return label(copy) + ", " + when(copy) + ", " + place(copy);
    }
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool chosen) override {
        if (row < 0 || row >= getNumRows()) return;
        const auto& copy = copies[static_cast<std::size_t>(row)];
        const auto& p = theme.colors;
        g.fillAll(chosen ? p.accent.withAlpha(0.18f) : row % 2 ? p.alternate : p.well);
        text(g, label(copy), {10, 4, width - 20, 18}, p.ink, 13, true);
        text(g, when(copy), {10, 22, width - 20, 16}, p.ink, 12);
        text(g, place(copy), {10, 38, width - 20, 16}, copy.project_changed ? p.danger : p.muted, 11);
        g.setColour(p.line);
        g.drawHorizontalLine(height - 1, 0, static_cast<float>(width));
    }
    void listBoxItemDoubleClicked(int, const juce::MouseEvent&) override { act(open_copy); }
    void returnKeyPressed(int) override { act(open_copy); }

    Theme& theme;
    std::vector<AutosaveInfo> copies;
    juce::ListBox list;
    juce::TextButton open{"Open"}, save{"Save as New File..."}, remove{"Delete Copy..."}, later{"Later"};
};

} // namespace kj::ui
