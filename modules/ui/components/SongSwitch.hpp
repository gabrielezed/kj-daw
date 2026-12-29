#pragma once

#include "../arrangement/VariantSwitch.hpp"

#include <kj/persistence.hpp>

#include <functional>

namespace kj::ui {

// HISTORY-006: the variant of the song, beside the project name. A song with one variant shows only a plus.
class SongSwitch final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr int plus_width = 22, compact_width = VariantSwitch::width, full_width = 220;
    static constexpr const char* older_mark = " (older)";
    explicit SongSwitch(Theme& appearance) : theme(appearance) {
        setTitle("Song variant");
        // The part being edited keeps the focus.
        setWantsKeyboardFocus(false);
        show({}, false);
    }

    std::function<void(const std::string&)> choose, rename; // An older version may be open, so the current name counts too.
    std::function<void()> create, show_all;

    // `older` says that an older version of the current variant is open.
    void show(const VersionHistory& history, bool older) {
        names.clear();
        current = 0;
        for (const auto& variant : history.variants) {
            if (variant.name == history.current) current = names.size();
            names.push_back(variant.name);
        }
        older_open = older;
        const auto name = names.empty() ? juce::String() : text_of(names[current]);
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

    juce::PopupMenu menu() {
        juce::PopupMenu result;
        for (std::size_t i = 0; i < names.size(); ++i)
            result.addItem(text_of(names[i]), true, i == current && !older_open, [this, name = names[i]] { if (choose) choose(name); });
        result.addSeparator();
        result.addItem("New Variant", [this] { if (create) create(); });
        result.addItem("Rename Variant...", [this, name = names[current]] { if (rename) rename(name); });
        result.addItem("Versions...    Ctrl+Alt+V", [this] { if (show_all) show_all(); });
        return result;
    }
    // Chooses the next or the previous variant, around the ends.
    void step(bool forward) {
        if (!several() || !choose) return;
        choose(names[(current + (forward ? 1 : names.size() - 1)) % names.size()]);
    }

    void paint(juce::Graphics& g) override {
        const auto& p = theme.colors;
        const auto area = getLocalBounds();
        if (several()) {
            VariantSwitch::paint(g, p, area, shortened(area.getWidth() - 2 * VariantSwitch::arrow), hover, 1.0f);
            return;
        }
        const auto body = area.toFloat().reduced(0.5f);
        const auto over = hover != VariantSwitch::Part::none;
        g.setColour(p.well);
        g.fillRoundedRectangle(body, 3.0f);
        g.setColour(over ? p.accent : p.line);
        g.drawRoundedRectangle(body, 3.0f, 1.0f);
        g.setColour(over ? p.accent : p.muted);
        const auto centre = body.getCentre();
        g.fillRect(juce::Rectangle<float>(9.0f, 1.6f).withCentre(centre));
        g.fillRect(juce::Rectangle<float>(1.6f, 9.0f).withCentre(centre));
    }
    void mouseMove(const juce::MouseEvent& e) override { point_at(VariantSwitch::part_at(getLocalBounds(), e.getPosition())); }
    void mouseExit(const juce::MouseEvent&) override { point_at(VariantSwitch::Part::none); }
    void mouseUp(const juce::MouseEvent& e) override {
        const auto part = VariantSwitch::part_at(getLocalBounds(), e.getPosition());
        if (part == VariantSwitch::Part::none || !isEnabled()) return;
        if (e.getNumberOfClicks() < 2) created = false;
        if (!several()) {
            created = true;
            if (create) create();
        } else if (created) return; // The second half of a double click on the plus, where an arrow is now.
        else if (part != VariantSwitch::Part::name && !e.mods.isPopupMenu()) step(part == VariantSwitch::Part::next);
        else menu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withDeletionCheck(*this));
    }

private:
    Theme& theme;
    std::vector<std::string> names;
    std::size_t current{};
    bool older_open{}, created{};
    VariantSwitch::Part hover = VariantSwitch::Part::none;

    bool several() const { return names.size() > 1; }
    static juce::String text_of(const std::string& name) { return juce::String::fromUTF8(name.c_str()); }
    static int width_of(const juce::String& value) { return juce::GlyphArrangement::getStringWidthInt(font(11, true), value); }
    juce::String count() const { return juce::String(static_cast<int>(current) + 1) + "/" + juce::String(static_cast<int>(names.size())); }
    juce::String tail() const { return "  " + count(); }
    juce::String label() const { return text_of(names[current]) + (older_open ? older_mark : "") + tail(); }
    // The number always stays readable. A long name is cut, and a narrow control shows the number alone.
    juce::String shortened(int room) const {
        const auto full = label();
        if (width_of(full) <= room) return full;
        auto name = text_of(names[current]);
        const auto end = juce::String::charToString(0x2026) + tail();
        while (name.length() > 3) {
            name = name.dropLastCharacters(1);
            if (width_of(name + end) <= room) return name + end;
        }
        return count();
    }
    void point_at(VariantSwitch::Part part) {
        if (part == hover) return;
        hover = part;
        repaint();
    }
};

} // namespace kj::ui
