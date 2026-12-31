#pragma once

#include "../theme/Theme.hpp"

#include <kj/project.hpp>

#include <functional>
#include <optional>

namespace kj::ui {

// The audio of one binding of an effect (ADR-096): a menu of the audio assets of the project, with arrows that step through them.
// A file dropped on it is imported and bound.
class AudioPicker final : public juce::Component, public juce::FileDragAndDropTarget {
public:
    struct Actions {
        std::function<void(AudioAssetId)> choose;           // 0 clears the binding.
        std::function<void(std::optional<juce::File>)> load; // Imports the file and binds it. Without one, asks for it.
        std::function<void(AudioAssetId)> restore;          // Asks for the original of a missing file.
    };
    static constexpr int height = 24;

    AudioPicker(Theme& appearance, const AudioBindingDescriptor& metadata, Actions commit)
        : theme(appearance), descriptor(metadata), actions(std::move(commit)), before(appearance, false), after(appearance, true) {
        const auto label = juce::String(std::string(descriptor.label));
        setTitle(label + " audio");
        menu.setTitle(label);
        menu.setTooltip("Audio of the project for " + label + ". You can also drop a file here.");
        menu.onChange = [this] {
            const auto id = menu.getSelectedId();
            if (id == clear_id) actions.choose({});
            else if (id == load_id) { show(items, bound); actions.load({}); }
            else if (id == restore_id) { show(items, bound); actions.restore(bound); }
            else if (id >= first_id) actions.choose(items[static_cast<std::size_t>(id - first_id)].id);
        };
        before.setTitle("Previous " + label);
        before.setTooltip("Previous audio asset");
        after.setTitle("Next " + label);
        after.setTooltip("Next audio asset");
        before.onClick = [this] { step(-1); };
        after.onClick = [this] { step(1); };
        for (auto* child : std::initializer_list<juce::Component*>{&menu, &before, &after}) addAndMakeVisible(child);
    }

    const AudioBindingDescriptor& binding() const noexcept { return descriptor; }

    void show(const Project& project, AudioAssetId value) {
        std::vector<Item> next;
        for (const auto& asset : project.assets)
            if (asset.metadata.channels <= descriptor.max_channels)
                next.push_back({asset.id, juce::String::fromUTF8(asset.name.c_str()), asset.content != nullptr});
        show(std::move(next), value);
    }
    bool isInterestedInFileDrag(const juce::StringArray& files) override {
        return files.size() == 1 && juce::File(files[0]).hasFileExtension("wav;wave;flac;mp3;ogg;aif;aiff");
    }
    void fileDragEnter(const juce::StringArray&, int, int) override { aim(true); }
    void fileDragExit(const juce::StringArray&) override { aim(false); }
    void filesDropped(const juce::StringArray& files, int, int) override {
        aim(false);
        actions.load(juce::File(files[0]));
    }
    void paintOverChildren(juce::Graphics& g) override {
        if (!aimed) return;
        g.setColour(theme.colors.accent.withAlpha(0.22f));
        g.fillRoundedRectangle(getLocalBounds().toFloat(), 4.0f);
        g.setColour(theme.colors.accent);
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(1.0f), 4.0f, 2.0f);
    }
    bool missing() const {
        const auto found = std::ranges::find(items, bound, &Item::id);
        return found != items.end() && !found->available;
    }
    // The place where the musician looks first: the original of a missing file, or a new one.
    void locate() {
        if (missing()) actions.restore(bound);
        else actions.load({});
    }

    void resized() override {
        auto area = getLocalBounds();
        before.setBounds(area.removeFromLeft(24));
        after.setBounds(area.removeFromRight(24));
        menu.setBounds(area.reduced(4, 0));
    }

private:
    struct Item {
        AudioAssetId id;
        juce::String name;
        bool available;
        bool operator==(const Item&) const = default;
    };
    struct Arrow final : juce::Button {
        Arrow(Theme& appearance, bool forward) : Button({}), theme(appearance), next(forward) { setWantsKeyboardFocus(true); }
        void paintButton(juce::Graphics& g, bool hover, bool) override {
            const auto area = getLocalBounds().toFloat().reduced(0.5f);
            g.setColour(theme.colors.panel.interpolatedWith(theme.colors.ink, hover && isEnabled() ? 0.18f : 0.08f));
            g.fillRoundedRectangle(area, 3.0f);
            g.setColour(hasKeyboardFocus(false) ? theme.colors.focus : theme.colors.line);
            g.drawRoundedRectangle(area, 3.0f, 1.0f);
            const auto centre = area.getCentre();
            const auto side = next ? 3.0f : -3.0f;
            juce::Path mark;
            mark.addTriangle(centre.x - side, centre.y - 5, centre.x - side, centre.y + 5, centre.x + side, centre.y);
            g.setColour(isEnabled() ? theme.colors.ink : theme.colors.muted.withAlpha(0.4f));
            g.fillPath(mark);
        }
        Theme& theme;
        bool next;
    };

    void show(std::vector<Item> next, AudioAssetId value) {
        const auto shown = next == items && menu.getNumItems() > 0;
        items = std::move(next);
        bound = value;
        if (!shown || missing() != offers_restore) {
            menu.clear(juce::dontSendNotification);
            menu.addItem("Empty", clear_id);
            menu.addItem("Load a File...", load_id);
            if (offers_restore = missing(); offers_restore) menu.addItem("Locate the Missing File...", restore_id);
            if (!items.empty()) menu.addSeparator();
            for (std::size_t i = 0; i < items.size(); ++i)
                menu.addItem(items[i].name + (items[i].available ? "" : " (Unavailable)"), first_id + static_cast<int>(i));
        }
        const auto found = std::ranges::find(items, bound, &Item::id);
        menu.setSelectedId(found == items.end() ? clear_id : first_id + static_cast<int>(found - items.begin()), juce::dontSendNotification);
        const auto place = found == items.end() ? items.size() : static_cast<std::size_t>(found - items.begin());
        before.setEnabled(!items.empty() && place > 0);
        after.setEnabled(!items.empty() && (place == items.size() || place + 1 < items.size()));
    }
    void step(int by) {
        if (items.empty()) return;
        const auto found = std::ranges::find(items, bound, &Item::id);
        // From an empty slot the arrows enter the list at its end or its start.
        const auto place = found == items.end() ? (by > 0 ? -1 : static_cast<int>(items.size())) : static_cast<int>(found - items.begin());
        const auto next = place + by;
        if (next >= 0 && next < static_cast<int>(items.size())) actions.choose(items[static_cast<std::size_t>(next)].id);
    }

    static constexpr int clear_id = 1, load_id = 2, restore_id = 3, first_id = 10;
    void aim(bool value) {
        aimed = value;
        repaint();
    }
    Theme& theme;
    bool aimed{}; // A file is over it.
    const AudioBindingDescriptor& descriptor;
    Actions actions;
    std::vector<Item> items;
    AudioAssetId bound;
    bool offers_restore{};
    juce::ComboBox menu;
    Arrow before, after;
};

} // namespace kj::ui
