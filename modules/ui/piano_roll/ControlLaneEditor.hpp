#pragma once

// ADR-058: the strip below the notes shows velocities or one MIDI control of the source as an envelope. A click adds a
// point and drags it, a double-click removes one and Shift+drag bends a segment, as in the automation lanes.

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"

#include <array>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace kj::ui {

class ControlLaneEditor {
public:
    explicit ControlLaneEditor(WorkspaceState& model) : state(model) {}

    std::optional<unsigned> control; // Without one the strip shows velocities.

    static juce::String label(unsigned id) {
        switch (id) {
            case control_pitch_bend: return "Pitch Bend";
            case control_pressure: return "Pressure";
            case 1: return "Mod Wheel";
            case 2: return "Breath";
            case 7: return "Volume";
            case 10: return "Pan";
            case 11: return "Expression";
            case 64: return "Sustain";
            case 71: return "Resonance";
            case 74: return "Brightness";
            default: return "CC " + juce::String(id);
        }
    }

    // Pitch bend reads as a share of the instrument's bend range.
    static juce::String value_text(unsigned id, int value) {
        if (id != control_pitch_bend) return juce::String(value);
        const auto percent = juce::roundToInt(100.0 * value / (value < 0 ? pitch_bend_limit : pitch_bend_limit - 1));
        return (percent > 0 ? "+" : "") + juce::String(percent) + "%";
    }

    static const ControlLane* find(const MidiSource& source, unsigned id) {
        const auto found = std::ranges::find(source.controls, id, &ControlLane::control);
        return found == source.controls.end() ? nullptr : &*found;
    }

    bool dragging() const { return drag.has_value(); }
    void cancel() { drag.reset(); }

    // `box` is the strip in the coordinates of the grid, whose left edge is tick `timeline.offset`.
    void paint(juce::Graphics& g, const Palette& p, const MidiSource& source, const Timeline& timeline, juce::Rectangle<int> box) const {
        const auto* stored = find(source, *control);
        const bool moving = drag && drag->source == source.id;
        const auto& points = moving ? drag->points : stored ? stored->points : none;
        const auto range = control_range(*control);
        const auto rest = range.first < 0 ? 0 : range.first;
        const auto base = y(rest, box);
        g.setColour(p.line);
        g.drawHorizontalLine(static_cast<int>(base), static_cast<float>(box.getX()), static_cast<float>(box.getRight()));
        if (points.empty()) {
            text(g, "Click to draw " + label(*control).toLowerCase(), box.withTrimmedLeft(8).withHeight(18), p.muted, 11);
            return;
        }
        const auto end = std::min(static_cast<float>(box.getRight()), timeline.x(source.length.value));
        juce::Path path;
        path.startNewSubPath(static_cast<float>(box.getX()), y(points.front().value, box));
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto x = timeline.x(points[i].at.value), top = y(points[i].value, box);
            path.lineTo(std::max(x, static_cast<float>(box.getX())), top);
            if (i + 1 == points.size() || points[i].curve == 0) continue;
            const auto next = timeline.x(points[i + 1].at.value), next_top = y(points[i + 1].value, box);
            constexpr int parts = 24;
            for (int part = 1; part < parts; ++part) {
                const auto t = static_cast<float>(part) / parts;
                const auto at = std::lerp(x, next, t);
                if (at > static_cast<float>(box.getX()))
                    path.lineTo(at, std::lerp(top, next_top, static_cast<float>(automation_progress(points[i].curve, t))));
            }
        }
        path.lineTo(std::max(end, path.getCurrentPosition().x), y(points.back().value, box));
        auto fill = path;
        fill.lineTo(fill.getCurrentPosition().x, base);
        fill.lineTo(static_cast<float>(box.getX()), base);
        fill.closeSubPath();
        g.setColour(p.accent.withAlpha(0.14f));
        g.fillPath(fill);
        g.setColour(p.accent);
        g.strokePath(path, juce::PathStrokeType(1.5f));
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto x = timeline.x(points[i].at.value), top = y(points[i].value, box);
            if (x < static_cast<float>(box.getX()) - 5 || x > static_cast<float>(box.getRight()) + 5) continue;
            g.setColour(moving && drag->index == i ? p.accent : p.panel);
            g.fillEllipse(x - 4, top - 4, 8, 8);
            g.setColour(p.accent);
            g.drawEllipse(x - 4, top - 4, 8, 8, 1.5f);
        }
        if (moving) {
            const auto& point = drag->points[drag->index];
            const auto readout = drag->bend ? "curve " + juce::String(point.curve) : value_text(*control, point.value);
            const int x = std::clamp(static_cast<int>(timeline.x(point.at.value)) + 9, box.getX() + 2, std::max(box.getX() + 2, box.getRight() - 66));
            const juce::Rectangle<int> plate{x, box.getY() + 4, 62, 18};
            g.setColour(p.panel);
            g.fillRoundedRectangle(plate.toFloat(), 3.0f);
            text(g, readout, plate, p.accent, 12, true, juce::Justification::centred);
        }
    }

    // Mouse positions are in the coordinates of `box`.
    void press(const juce::MouseEvent& e, juce::Point<int> at, const MidiSource& source, const Timeline& timeline,
               std::int64_t snap, juce::Rectangle<int> box) {
        const auto* stored = find(source, *control);
        auto points = stored ? stored->points : none;
        std::optional<std::size_t> hit;
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto dx = timeline.x(points[i].at.value) - static_cast<float>(at.x);
            const auto dy = y(points[i].value, box) - static_cast<float>(at.y);
            if (dx * dx + dy * dy <= 49.0f) hit = i;
        }
        if (e.getNumberOfClicks() > 1) {
            if (!hit) return;
            points.erase(points.begin() + static_cast<std::ptrdiff_t>(*hit));
            commit(source.id, std::move(points), state.view.revision);
            return;
        }
        if (timeline.tick_at(at.x) >= static_cast<double>(source.length.value)) return;
        if (!hit && e.mods.isShiftDown()) {
            const auto next = std::ranges::upper_bound(points, timeline.tick(at.x), {}, [](const AutomationPoint& p) { return p.at.value; });
            if (next == points.begin() || next == points.end()) return;
            const auto index = static_cast<std::size_t>(next - points.begin()) - 1;
            const auto curve = points[index].curve;
            drag = Drag{state.view.revision, state.generation, source.id, std::move(points), index, false, std::pair{at.y, curve}};
            return;
        }
        bool added = false;
        if (!hit) {
            const auto raw = timeline.tick(at.x);
            const Tick tick{std::clamp<std::int64_t>(e.mods.isAltDown() ? raw : snap_to(raw, snap), 0, source.length.value - 1)};
            // The value before the first point holds back to the start, so a new lane begins at rest.
            if (points.empty() && tick.value > 0)
                if (const auto rest = control_rest(*control)) points.push_back({{}, *rest});
            const auto place = std::ranges::lower_bound(points, tick, {}, &AutomationPoint::at);
            hit = static_cast<std::size_t>(place - points.begin());
            const auto value = value_at(at.y, box);
            if (place != points.end() && place->at == tick) place->value = value;
            else points.insert(place, {tick, value});
            added = true;
        }
        drag = Drag{state.view.revision, state.generation, source.id, std::move(points), *hit, added, {}};
    }

    void move(const juce::MouseEvent& e, juce::Point<int> at, const MidiSource& source, const Timeline& timeline,
              std::int64_t snap, juce::Rectangle<int> box) {
        if (!drag) return;
        auto& d = *drag;
        if (d.generation != state.generation || d.base != state.view.revision || d.source != source.id) { cancel(); return; }
        if (d.bend) {
            const auto rising = d.points[d.index + 1].value >= d.points[d.index].value;
            d.points[d.index].curve = std::clamp(d.bend->second + (at.y - d.bend->first) * (rising ? 1 : -1),
                                                 -automation_curve_limit, automation_curve_limit);
            d.changed = true;
            return;
        }
        if (e.getDistanceFromDragStart() < 2 && !d.changed) return;
        const auto raw = timeline.tick(at.x);
        const auto lower = d.index > 0 ? d.points[d.index - 1].at.value + 1 : std::int64_t{};
        const auto upper = d.index + 1 < d.points.size() ? d.points[d.index + 1].at.value - 1 : source.length.value - 1;
        d.points[d.index].at = {std::clamp(e.mods.isAltDown() ? raw : snap_to(raw, snap), lower, std::max(lower, upper))};
        d.points[d.index].value = value_at(at.y, box);
        d.changed = true;
    }

    // Returns true when a drag ended here.
    bool release() {
        if (!drag) return false;
        auto done = std::move(*drag);
        drag.reset();
        if (done.changed && done.generation == state.generation && done.base == state.view.revision)
            commit(done.source, std::move(done.points), done.base);
        return true;
    }

    void clear(const MidiSource& source) {
        if (control && find(source, *control)) commit(source.id, {}, state.view.revision);
    }

    // Offers velocity, the usual controls and every controller by number. Those with a lane carry a `*`.
    void menu(const MidiSource& source, std::function<void(std::optional<unsigned>, bool)> chosen) const {
        constexpr int first = 10, velocity_id = 1, clear_id = 2;
        const auto name = [&](unsigned id) { return label(id) + (find(source, id) ? "  *" : ""); };
        const auto add = [&](juce::PopupMenu& m, unsigned id, const juce::String& title) {
            m.addItem(first + static_cast<int>(id), title, true, control == id);
        };
        juce::PopupMenu m;
        m.addItem(velocity_id, "Velocity", true, !control);
        m.addSeparator();
        for (const auto id : {control_pitch_bend, 1u, 11u, 7u, 64u, 74u, control_pressure}) add(m, id, name(id));
        juce::PopupMenu all;
        for (unsigned start = 0; start <= max_controller; start += 20) {
            juce::PopupMenu page;
            for (unsigned id = start; id < start + 20 && id <= max_controller; ++id) {
                const auto named = label(id);
                add(page, id, (named.startsWith("CC ") ? named : "CC " + juce::String(id) + "  " + named) + (find(source, id) ? "  *" : ""));
            }
            all.addSubMenu("CC " + juce::String(start) + " to " + juce::String(start + 19), page);
        }
        m.addSubMenu("All Controllers", all);
        if (control) {
            m.addSeparator();
            m.addItem(clear_id, "Clear " + label(*control), find(source, *control) != nullptr);
        }
        const auto current = control;
        m.showMenuAsync({}, [chosen = std::move(chosen), current](int result) {
            if (result == velocity_id) chosen({}, false);
            else if (result == clear_id) chosen(current, true);
            else if (result >= first) chosen(static_cast<unsigned>(result - first), false);
        });
    }

    int value_at(int row, juce::Rectangle<int> box) const {
        const auto range = control_range(*control);
        const auto share = std::clamp(1.0 - (row - box.getY() - margin) / static_cast<double>(std::max(1, box.getHeight() - 2 * margin)), 0.0, 1.0);
        const auto value = range.first + static_cast<int>(std::lround(share * (range.second - range.first)));
        // The wheel rests in the middle: a few pixels around it are the exact center.
        return *control == control_pitch_bend && std::abs(row - y(0, box)) <= 3.0f ? 0 : value;
    }

private:
    static constexpr int margin = 6;
    inline static const std::vector<AutomationPoint> none{};
    struct Drag {
        Revision base;
        std::uint64_t generation;
        SourceId source;
        std::vector<AutomationPoint> points;
        std::size_t index;
        bool changed;
        std::optional<std::pair<int, int>> bend; // The mouse row and curve where a Shift+drag on a segment began.
    };
    WorkspaceState& state;
    std::optional<Drag> drag;

    float y(int value, juce::Rectangle<int> box) const {
        const auto range = control_range(*control);
        const auto share = static_cast<float>(value - range.first) / static_cast<float>(range.second - range.first);
        return static_cast<float>(box.getY() + margin) + (1.0f - share) * static_cast<float>(box.getHeight() - 2 * margin);
    }

    void commit(SourceId source, std::vector<AutomationPoint> points, Revision base) {
        const std::array<Command, 1> commands{SetSourceControl{source, *control, std::move(points)}};
        state.commit(commands, base);
    }
};

} // namespace kj::ui
