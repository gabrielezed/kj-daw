#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"

namespace kj::ui {

class AssetLibrary final : public juce::Component, private juce::ListBoxModel {
public:
    AssetLibrary(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("Project audio assets");
        list.setModel(this);
        list.setTitle("Project audio assets");
        list.setRowHeight(38);
        search.setTitle("Search audio assets");
        search.setTextToShowWhenEmpty("Search assets", theme.colors.muted);
        search.onTextChange = [this] { update_rows(); };
        name.setTitle("Asset name. Press Enter to rename.");
        name.setInputRestrictions(160);
        name.onReturnKey = [this] {
            if (selected()) apply(RenameAudioAsset{selection, name.getText().toStdString()});
        };
        name.onEscapeKey = [this] { update_selection(); list.grabKeyboardFocus(); };
        import.onClick = [this] { if (choose_files) choose_files({}); };
        restore.onClick = [this] { if (selected() && choose_files) choose_files(selection); };
        place.onClick = [this] { if (selected() && place_audio) place_audio(*selected()); };
        preview.onClick = [this] { audition(); };
        remove.onClick = [this] { if (selected()) apply(RemoveAudioAsset{selection}); };
        for (auto* component : std::initializer_list<juce::Component*>{&list, &search, &name, &import, &restore, &preview, &place, &remove})
            addAndMakeVisible(component);
    }

    ~AssetLibrary() override { list.setModel(nullptr); }

    std::function<void(AudioAssetId)> choose_files;
    std::function<void(const AudioAsset&)> preview_audio, place_audio;
    std::function<void(const juce::String&)> report;

    void refresh() {
        if (generation != state.generation) {
            generation = state.generation;
            selection = {};
        }
        if (shown != state.view.project) {
            shown = state.view.project;
            update_rows();
        }
    }

    void set_busy(bool value) {
        busy = value;
        update_selection();
    }

    void select(AudioAssetId id) {
        const auto row = std::ranges::find(items, id);
        if (row != items.end()) list.selectRow(static_cast<int>(row - items.begin()));
        else list.deselectAllRows();
    }

    void apply_theme() {
        list.setColour(juce::ListBox::backgroundColourId, theme.colors.panel);
        for (auto* editor : {&search, &name}) {
            editor->setColour(juce::TextEditor::textColourId, theme.colors.ink);
            editor->applyColourToAllText(theme.colors.ink);
        }
        search.setTextToShowWhenEmpty("Search assets", theme.colors.muted);
        name.setTextToShowWhenEmpty("Rename and press Enter", theme.colors.muted);
        repaint();
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(6, 0);
        bounds.removeFromTop(25);
        search.setBounds(bounds.removeFromTop(26).reduced(0, 1));
        auto row = bounds.removeFromTop(26);
        import.setBounds(row.removeFromLeft(row.getWidth() / 2).reduced(1));
        restore.setBounds(row.reduced(1));
        row = bounds.removeFromBottom(27);
        preview.setBounds(row.removeFromLeft(row.getWidth() / 2).reduced(1));
        remove.setBounds(row.reduced(1));
        place.setBounds(bounds.removeFromBottom(28).reduced(1));
        name.setBounds(bounds.removeFromBottom(27).reduced(0, 1));
        waveform_area = bounds.removeFromBottom(std::clamp(bounds.getHeight() / 3, 0, 72)).reduced(0, 3);
        list.setBounds(bounds);
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, "Audio Assets", getLocalBounds().removeFromTop(25).reduced(8, 0), theme.colors.ink, 13, true);
        if (const auto* asset = selected(); asset && asset->content && !waveform_area.isEmpty()) {
            g.setColour(theme.colors.well);
            g.fillRect(waveform_area);
            const auto view = waveform_area.toFloat().reduced(2);
            g.setColour(theme.colors.line);
            g.drawHorizontalLine(waveform_area.getCentreY(), view.getX(), view.getRight());
            g.setColour(theme.colors.accent);
            const auto bins = asset->content->waveform();
            const auto half = view.getHeight() / 2;
            for (std::size_t i = 0; i < bins.size(); ++i) {
                const auto x = view.getX() + static_cast<float>(i) * view.getWidth() / static_cast<float>(bins.size());
                g.drawLine(x, view.getCentreY() - bins[i].low * half,
                           x, view.getCentreY() - bins[i].high * half, 1.0f);
            }
        }
    }

private:
    WorkspaceState& state;
    Theme& theme;
    juce::ListBox list;
    juce::TextEditor search, name;
    juce::TextButton import{"Import Audio..."}, restore{"Restore..."}, preview{"Audition"}, place{"New Track at Playhead"}, remove{"Remove"};
    std::vector<AudioAssetId> items;
    std::shared_ptr<const Project> shown;
    AudioAssetId selection;
    std::uint64_t generation{};
    bool busy{};
    juce::Rectangle<int> waveform_area;

    const AudioAsset* selected() const { return find_asset(*state.view.project, selection); }
    const AudioAsset* at(int row) const {
        return row >= 0 && static_cast<std::size_t>(row) < items.size()
            ? find_asset(*state.view.project, items[static_cast<std::size_t>(row)]) : nullptr;
    }

    int getNumRows() override { return static_cast<int>(items.size()); }

    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool active) override {
        const auto* asset = at(row);
        if (!asset) return;
        const auto& palette = theme.colors;
        g.fillAll(active ? palette.well.interpolatedWith(palette.accent, 0.22f) : palette.well);
        text(g, juce::String(asset->name), {8, 1, width - 16, 20}, palette.ink, 13, true);
        const auto& media = asset->metadata;
        juce::String detail = juce::String(static_cast<double>(media.frames) / media.rate, 3) + " s  /  " +
            (media.channels == 1 ? "Mono" : "Stereo");
        switch (asset->availability()) {
        case AssetAvailability::available: if (asset->content->on_disk()) detail += "  /  Plays from disk"; break;
        case AssetAvailability::missing: detail += "  /  Missing"; break;
        case AssetAvailability::corrupt: detail += "  /  Corrupt"; break;
        case AssetAvailability::resource_limit: detail += "  /  No room in memory or on the temporary disk"; break;
        }
        text(g, detail, {8, 20, width - 16, height - 20}, asset->content ? palette.muted : palette.danger, 11);
    }

    juce::String getNameForRow(int row) override {
        const auto* asset = at(row);
        return asset ? juce::String(asset->name) : juce::String{};
    }
    void listBoxItemDoubleClicked(int, const juce::MouseEvent&) override { audition(); }
    void returnKeyPressed(int) override { audition(); }
    void selectedRowsChanged(int row) override {
        const auto* asset = at(row);
        selection = asset ? asset->id : AudioAssetId{};
        update_selection();
    }

    void update_rows() {
        const auto prior = selection;
        items.clear();
        const auto filter = search.getText().trim();
        for (const auto& asset : state.view.project->assets)
            if (filter.isEmpty() || juce::String(asset.name).containsIgnoreCase(filter)) items.push_back(asset.id);
        list.updateContent();
        list.deselectAllRows();
        select(prior);
        list.repaint();
        update_selection();
    }

    void update_selection() {
        const auto* asset = selected();
        import.setEnabled(!busy);
        restore.setEnabled(!busy && asset && !asset->content);
        preview.setEnabled(asset && asset->content);
        place.setEnabled(asset && asset->content);
        remove.setEnabled(asset && !uses_audio_asset(*state.view.project, selection));
        name.setEnabled(asset != nullptr);
        name.setText(asset ? juce::String(asset->name) : juce::String{}, false);
        repaint();
    }

    void audition() {
        if (const auto* asset = selected(); asset && asset->content && preview_audio) preview_audio(*asset);
    }

    void apply(Command command) {
        try { state.commit({std::move(command)}); }
        catch (const std::exception& error) { if (report) report(error_text(error)); }
    }
};

} // namespace kj::ui
