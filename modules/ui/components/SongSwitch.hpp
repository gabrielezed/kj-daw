#pragma once

#include "VariantControl.hpp"

#include <kj/persistence.hpp>

#include <algorithm>
#include <functional>

namespace kj::ui {

// HISTORY-006: the variant of the song, beside the project name. A song with one variant shows only a plus.
class SongSwitch final : public VariantControl {
public:
    static constexpr int plus_width = 22, compact_width = VariantSwitch::width, full_width = 220;
    static constexpr const char* older_mark = " (older)";
    explicit SongSwitch(Theme& appearance) : VariantControl(appearance) {
        setTitle("Song variant");
        show({}, false);
    }

    std::function<void(const std::string&)> choose, rename; // An older version may be open, so the current name counts too.
    std::function<void()> show_all;

    // `older` says that an older version of the current variant is open.
    void show(const VersionHistory& history, bool older) {
        names.clear();
        current = 0;
        for (const auto& variant : history.variants) {
            if (variant.name == history.current) current = names.size();
            names.push_back(variant.name);
        }
        older_open = older;
        const auto name = names.empty() ? juce::String() : text_of(names[*current]);
        setTooltip(!several() ? juce::String("Try a variant of the song. This version stays as it is, and you go on with a copy.")
                              : "Song variant: " + name + (older ? ", an older version of it" : "") +
                                    "\nThe arrows change variant while the song plays. Click the name for the list.");
        setDescription(several() ? name + (older ? ", older version" : "") + ", " + count() : juce::String("One variant"));
        repaint();
    }

    // The width it asks for in the room there is. It fits every name, so that the arrows stay under the pointer.
    int fitting(int room) const {
        if (!several()) return plus_width;
        if (room < compact_width + 50) return compact_width;
        int widest = 0;
        for (const auto& name : names) widest = std::max(widest, width_of(text_of(name)));
        return std::min({room, full_width, widest + width_of((older_open ? older_mark : "") + tail()) + 2 * VariantSwitch::arrow + 10});
    }

    juce::PopupMenu menu() override {
        juce::PopupMenu result;
        for (std::size_t i = 0; i < names.size(); ++i)
            result.addItem(text_of(names[i]), true, current == i && !older_open, [this, name = names[i]] { if (choose) choose(name); });
        result.addSeparator();
        result.addItem("New Variant", [this] { if (create) create(); });
        result.addItem("Rename Variant...", [this, name = names[*current]] { if (rename) rename(name); });
        result.addItem("Versions...    Ctrl+Alt+V", [this] { if (show_all) show_all(); });
        return result;
    }

private:
    bool older_open{};

    void choose_index(std::size_t index) override {
        if (choose) choose(names[index]);
    }
    // The number always stays readable. A long name is cut, and a narrow control shows the number alone.
    juce::String shown(int room) const override {
        const auto name = text_of(names[*current]);
        const auto full = name + (older_open ? older_mark : "") + tail();
        if (width_of(full) <= room) return full;
        const auto shorter = cut(name, tail(), room);
        return shorter.isEmpty() ? count() : shorter;
    }
};

} // namespace kj::ui
