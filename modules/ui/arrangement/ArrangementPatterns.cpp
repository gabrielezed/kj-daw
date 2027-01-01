#include "Arrangement.hpp"

namespace kj::ui {

void Arrangement::paint_patterns(juce::Graphics& g, const Palette& palette) const {
    const auto& project = *state.view.project;
    const int y = marker_bottom();
    g.setColour(palette.line);
    g.drawHorizontalLine(y + pattern_height - 1, 0, static_cast<float>(getWidth() - header_width));
    std::map<PatternId, int> uses;
    for (const auto& placement : project.pattern_placements) ++uses[placement.pattern];
    for (const auto& placement : project.pattern_placements) {
        const auto* pattern = find_pattern(project, placement.pattern);
        const auto start = pattern_drag && pattern_drag->id == placement.id ? pattern_drag->target : placement.start;
        const auto left = timeline.x(start.value), right = timeline.x(start.value + pattern->length.value);
        if (right < 0.f || left > static_cast<float>(getWidth() - header_width)) continue;
        const auto colour = track_colour(pattern->id.value);
        const juce::Rectangle<float> area{left, static_cast<float>(y + 3), std::max(3.f, right - left - 1.f),
                                         static_cast<float>(pattern_height - 6)};
        const auto selected = state.selection.pattern_placement == placement.id;
        g.setColour(colour.withAlpha(selected ? 0.8f : 0.34f));
        g.fillRoundedRectangle(area, 3.f);
        g.setColour(selected ? palette.focus : colour);
        g.drawRoundedRectangle(area.reduced(0.5f), 3.f, selected ? 2.f : 1.f);
        auto label = juce::String(pattern->name);
        if (uses[pattern->id] > 1) label += "  [Linked]";
        text(g, label, area.toNearestInt().reduced(6, 2), palette.ink, 12, true);
    }
    for (const auto& part : project.parts)
        if (part.track == pattern_row && stands_alone(project, part))
            paint_part(g, palette, part, static_cast<float>(y + pattern_height) - 2.0f, row_switch(part));
    if (project.pattern_placements.empty())
        text(g, "Double-click to place the selected pattern", {10, y, 300, pattern_height}, palette.muted, 11);
}

void Arrangement::pattern_mouse(const juce::MouseEvent& e) {
    const auto target = Tick{snapped(timeline.tick(e.x - header_width))};
    auto placement = PatternPlacement{};
    const auto snapshot = state.view.project;
    const auto& entries = snapshot->pattern_placements;
    if (e.x >= header_width)
        for (auto item = entries.rbegin(); item != entries.rend(); ++item) {
            const auto* pattern = find_pattern(*snapshot, item->pattern);
            const auto first = header_width + timeline.x(item->start.value);
            const auto end = header_width + timeline.x(item->start.value + pattern->length.value);
            if (e.x >= first && e.x < std::max(first + 3.f, end)) { placement = *item; break; }
        }
    if (placement.id.value == 0) {
        state.selection.pattern_placement = {};
        state.publish();
        if (e.x >= header_width && e.getNumberOfClicks() > 1 && placePattern) placePattern(target);
        else if (e.x < header_width && rackOpened) rackOpened();
        return;
    }

    state.selection.choose({}, {}, false);
    state.selection.pattern_placement = placement.id;
    state.selection.piano = false;
    state.publish();
    const auto* pattern = find_pattern(*snapshot, placement.pattern);
    if (e.mods.isPopupMenu()) {
        juce::PopupMenu menu;
        const Tick next{placement.start.value + pattern->length.value};
        const bool can_repeat = next.value <= max_tick - pattern->length.value;
        menu.addItem(1, "Open in Channel Rack");
        menu.addItem(2, "Duplicate Linked", can_repeat);
        menu.addItem(3, "Duplicate Independently", can_repeat);
        menu.addItem(4, "Make Unique");
        menu.addItem(5, "Delete Placement");
        const SafePointer<Arrangement> arrangement(this);
        const auto base = state.view.revision;
        const auto generation = state.generation;
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({e.getScreenX(), e.getScreenY(), 1, 1}),
            [arrangement, placement, next, base, generation](int action) {
                if (!arrangement || action == 0 || arrangement->state.generation != generation ||
                    arrangement->state.view.revision != base) return;
                if (action == 1) { if (arrangement->rackOpened) arrangement->rackOpened(); return; }
                arrangement->perform([&] {
                    auto& model = arrangement->state;
                    if (action == 2 || action == 3) {
                        const auto ids = model.commit({DuplicatePatternPlacement{placement.id, next, action == 3}});
                        model.selection.pattern_placement = {ids.front()};
                        model.publish();
                    } else if (action == 4) {
                        model.commit({MakePatternUnique{placement.id}});
                    } else {
                        model.commit({RemovePatternPlacement{placement.id}});
                    }
                });
            });
    } else if (e.getNumberOfClicks() > 1) {
        if (rackOpened) rackOpened();
    } else {
        pattern_drag = PatternDrag{state.view.revision, state.generation, placement.id, placement.start,
                                   pattern->length, placement.start, e.x};
    }
}

} // namespace kj::ui
