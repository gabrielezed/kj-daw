#pragma once

#include "../core/WorkspaceState.hpp"
#include "../theme/Theme.hpp"
#include "TagButton.hpp"

namespace kj::ui {

// Reorders the effects of one chain by dragging a row (#239). The drag holds the effect by its ID and ends without a
// change when the chain it started on is no longer the one shown.
class InsertDrag {
public:
    struct Chain {
        std::uint64_t channel{}, generation{};
        std::vector<SlotId> slots;
        bool operator==(const Chain&) const = default;
    };
    std::function<Chain()> chain;                            // What the list shows now.
    std::function<juce::Rectangle<int>(std::size_t)> bounds; // Of a row, in the list.
    std::function<void()> changed;                           // Paints the list again.
    std::function<void(SlotId, unsigned)> drop;              // To its final position.

    static Chain describe(std::uint64_t channel, std::uint64_t generation, const std::vector<Insert>* inserts) {
        Chain result{channel, generation, {}};
        if (inserts) for (const auto& insert : *inserts) result.slots.push_back(insert.id);
        return result;
    }

    bool active() const noexcept { return held.has_value(); }
    void begin(std::size_t row) {
        auto now = chain();
        if (row >= now.slots.size()) return;
        held = std::move(now);
        from = to = row;
        changed();
    }
    void move(int y) {
        if (!check()) return;
        std::size_t gap = 0; // How many rows stay above the pointer.
        while (gap < held->slots.size() && bounds(gap).getCentreY() < y) ++gap;
        to = gap > from ? gap - 1 : gap;
        changed();
    }
    void release() {
        if (!check()) return;
        const auto slot = held->slots[from];
        const auto position = to;
        cancel();
        if (position != from) drop(slot, static_cast<unsigned>(position));
    }
    bool cancel() {
        if (!std::exchange(held, std::nullopt)) return false;
        changed();
        return true;
    }
    // Call when the shown chain may have changed.
    bool check() {
        if (held && chain() != *held) cancel();
        return held.has_value();
    }
    // Marks the dragged row and the place where it will land.
    void paint(juce::Graphics& g, const Palette& colors) const {
        if (!held) return;
        const auto row = bounds(from).toFloat();
        g.setColour(colors.focus.withAlpha(0.2f));
        g.fillRoundedRectangle(row, 4.0f);
        g.setColour(colors.focus);
        g.drawRoundedRectangle(row.reduced(1.0f), 4.0f, 2.0f);
        if (to == from) return;
        const auto target = bounds(to).toFloat();
        const auto y = to > from ? target.getBottom() + 1.0f : target.getY() - 1.0f;
        g.fillRoundedRectangle(target.getX(), y - 1.5f, target.getWidth(), 3.0f, 1.5f);
        g.fillEllipse(target.getX() - 4.0f, y - 4.0f, 8.0f, 8.0f);
    }

private:
    std::optional<Chain> held;
    std::size_t from{}, to{};
};

// One effect in the list of a chain. A click picks it, a drag moves it.
class InsertRow final : public juce::TextButton {
public:
    std::function<void()> menu; // Right-click.
    TagText tag;                // What the effect is labelled with, at the right of its name.
    const Palette* colors{};

    void attach(InsertDrag& reorder, std::size_t position) {
        drag = &reorder;
        index = position;
    }
    void mouseDown(const juce::MouseEvent& e) override {
        moved = false;
        secondary = e.mods.isPopupMenu();
        if (!secondary) juce::TextButton::mouseDown(e);
        else if (isEnabled() && menu) menu();
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (secondary || !isEnabled()) return;
        if (!moved) {
            if (e.getDistanceFromDragStart() < threshold) { juce::TextButton::mouseDrag(e); return; }
            moved = true;
            setState(buttonNormal); // The release is no click any more.
            drag->begin(index);
        }
        drag->move(e.getPosition().y + getY());
    }
    void mouseUp(const juce::MouseEvent& e) override {
        if (std::exchange(secondary, false)) return;
        if (std::exchange(moved, false)) drag->release();
        else juce::TextButton::mouseUp(e);
    }
    void paintButton(juce::Graphics& g, bool hover, bool down) override {
        const auto lit = getToggleState();
        getLookAndFeel().drawButtonBackground(g, *this, findColour(lit ? buttonOnColourId : buttonColourId), hover, down);
        const auto ink = findColour(lit ? textColourOnId : textColourOffId).withMultipliedAlpha(isEnabled() ? 1.0f : 0.5f);
        if (isEnabled()) {
            g.setColour(ink.withMultipliedAlpha(hover ? 0.85f : 0.45f));
            for (int i = 0; i < 6; ++i)
                g.fillEllipse(8.0f + 4.0f * static_cast<float>(i % 2), static_cast<float>(getHeight()) * 0.5f - 5.5f + 4.0f * static_cast<float>(i / 2), 2.2f, 2.2f);
        }
        auto area = getLocalBounds().withTrimmedLeft(22).withTrimmedRight(6);
        if (colors && tag.shown.isNotEmpty()) {
            // The name gives way first, but keeps half of the row.
            const auto name = static_cast<int>(std::ceil(juce::GlyphArrangement::getStringWidth(font(13), getButtonText()))) + 2;
            const auto left = area.removeFromLeft(std::min(name, area.getWidth() / 2));
            paint_tag(g, tag, area.withTrimmedLeft(10), ink.withMultipliedAlpha(tag.outdated ? 0.6f : 0.85f), *colors);
            area = left;
        }
        ui::text(g, getButtonText(), area, ink, 13);
    }

private:
    static constexpr int threshold = 5;
    InsertDrag* drag{};
    std::size_t index{};
    bool moved{}, secondary{};
};

} // namespace kj::ui
