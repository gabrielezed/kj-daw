#pragma once

#include "../arrangement/VariantSwitch.hpp"

#include <functional>
#include <optional>
#include <vector>

namespace kj::ui {

// The variant switch as a component: a plus while there is one version, then arrows around the name (VARIANT-002).
class VariantControl : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit VariantControl(Theme& appearance) : theme(appearance) {
        // The part being edited keeps the focus.
        setWantsKeyboardFocus(false);
        setMouseClickGrabsKeyboardFocus(false);
    }

    bool several() const { return names.size() > 1; }
    virtual juce::PopupMenu menu() = 0;
    // Chooses the next or the previous variant, around the ends.
    void step(bool forward) {
        if (!several()) return;
        const auto count = names.size();
        choose_index(current ? (*current + (forward ? 1 : count - 1)) % count : forward ? 0 : count - 1);
    }

    std::function<void()> create;

    void paint(juce::Graphics& g) override {
        const auto& p = theme.colors;
        const auto area = getLocalBounds();
        if (several()) VariantSwitch::paint(g, p, area, shown(area.getWidth() - 2 * VariantSwitch::arrow), hover, 1.0f);
        else VariantSwitch::paint_plus(g, p, area, hover != VariantSwitch::Part::none);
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

protected:
    virtual void choose_index(std::size_t index) = 0;
    virtual juce::String shown(int room) const = 0; // The name, as it fits between the arrows.

    juce::String count() const {
        return current ? juce::String(static_cast<int>(*current) + 1) + "/" + juce::String(static_cast<int>(names.size())) : juce::String();
    }
    juce::String tail() const { return current ? "  " + count() : juce::String(); }
    static juce::String text_of(const std::string& name) { return juce::String::fromUTF8(name.c_str()); }
    static int width_of(const juce::String& value) { return juce::GlyphArrangement::getStringWidthInt(font(11, true), value); }
    // Cuts the name until it fits with what follows, or returns nothing.
    static juce::String cut(juce::String name, const juce::String& after, int room) {
        const auto end = juce::String::charToString(0x2026) + after;
        while (name.length() > 3) {
            name = name.dropLastCharacters(1);
            if (width_of(name + end) <= room) return name + end;
        }
        return {};
    }

    Theme& theme;
    std::vector<std::string> names;
    std::optional<std::size_t> current; // None when what it covers plays different ones.

private:
    bool created{};
    VariantSwitch::Part hover = VariantSwitch::Part::none;
    void point_at(VariantSwitch::Part part) {
        if (part == hover) return;
        hover = part;
        repaint();
    }
};

} // namespace kj::ui
