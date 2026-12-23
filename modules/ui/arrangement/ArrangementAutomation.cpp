// AUTO-001 automation envelopes drawn over the arrangement rows. In automation mode a click adds
// a breakpoint and drags it, a double-click removes one, and a right-click chooses the parameter.
#include "Arrangement.hpp"
#include "../inspector/DeviceControl.hpp"

namespace kj::ui {
namespace {
constexpr int point_radius = 4;
constexpr int envelope_margin = 6;

const Automation* find_automation(const Track& track, const Arrangement::AutomationTarget& target) {
    const auto found = std::ranges::find_if(track.automation, [&](const Automation& lane) {
        return lane.slot == target.slot && lane.parameter == target.parameter;
    });
    return found == track.automation.end() ? nullptr : &*found;
}

std::vector<AutomationPoint> sorted(std::vector<AutomationPoint> points) {
    std::ranges::stable_sort(points, {}, [](const AutomationPoint& p) { return p.at.value; });
    // One point per tick: the last one placed wins.
    std::vector<AutomationPoint> unique;
    for (const auto& point : points) {
        if (!unique.empty() && unique.back().at == point.at) unique.back() = point;
        else unique.push_back(point);
    }
    return unique;
}
} // namespace

Arrangement::AutomationTarget Arrangement::automation_target(const Track& track) const {
    const auto found = automation_targets.find(track.id.value);
    if (found == automation_targets.end()) return {};
    Automation probe{found->second.slot, found->second.parameter, {}};
    if (!automation_range(track.inserts, true, probe)) return {};
    return found->second;
}

const ParameterDescriptor* Arrangement::automation_descriptor(const Track& track, const AutomationTarget& target) const {
    const auto slot = std::ranges::find(track.inserts, target.slot, &Insert::id);
    const auto* provider = target.slot.value == 0 || slot == track.inserts.end() ? nullptr : state.devices.processor_effect(slot->type);
    if (!provider) return nullptr;
    const auto found = std::ranges::find(provider->parameters, std::string_view(target.parameter), &ParameterDescriptor::id);
    return found == provider->parameters.end() ? nullptr : &*found;
}

Arrangement::AutomationBounds Arrangement::automation_bounds(const Track& track, const AutomationTarget& target) const {
    if (const auto* descriptor = automation_descriptor(track, target))
        return {automation_encode(*descriptor, descriptor->minimum), automation_encode(*descriptor, descriptor->maximum),
                descriptor->scale};
    if (target.slot.value != 0) return {0, automation_normalized};
    if (target.parameter == "pan") return {-pan_limit, pan_limit};
    // Show gain from -60 dB; dragging to the bottom edge writes silence.
    return {min_gain, max_gain};
}

int Arrangement::automation_default(const Track& track, const AutomationTarget& target) const {
    if (target.slot.value == 0) return target.parameter == "pan" ? track.mix.pan : track.mix.gain;
    const auto* descriptor = automation_descriptor(track, target);
    if (!descriptor) return automation_normalized / 2;
    const auto slot = std::ranges::find(track.inserts, target.slot, &Insert::id);
    const auto* stored = device_value(slot->state, target.parameter);
    return automation_encode(*descriptor, std::visit([](auto item) { return static_cast<double>(item); },
                                                     stored ? *stored : descriptor->initial));
}

juce::String Arrangement::automation_label(const Track& track, const AutomationTarget& target) const {
    if (target.slot.value == 0) return target.parameter == "pan" ? "Pan" : "Volume";
    const auto slot = std::ranges::find(track.inserts, target.slot, &Insert::id);
    juce::String name = target.parameter;
    if (slot != track.inserts.end()) {
        try {
            name = juce::String(std::string(state.devices.effect_parameter(slot->state, target.parameter).label));
        } catch (const std::exception&) {}
        const auto* provider = state.devices.processor_effect(slot->type);
        if (provider) name = juce::String(std::string(provider->name)) + ": " + name;
    }
    return name;
}

float Arrangement::automation_y(int value, AutomationBounds bounds, EnvelopeBox box) const {
    const auto height = static_cast<float>(std::max(1, box.height - 2 * envelope_margin));
    const auto clamped = std::clamp(value, bounds.first, bounds.second);
    const auto fraction = static_cast<float>(scale_position(bounds.scale, bounds.first, bounds.second, clamped));
    return static_cast<float>(box.top + envelope_margin) + (1.0f - fraction) * height;
}

int Arrangement::automation_value_at(int y, AutomationBounds bounds, EnvelopeBox box) const {
    const auto height = static_cast<double>(std::max(1, box.height - 2 * envelope_margin));
    const auto fraction = std::clamp(1.0 - (y - box.top - envelope_margin) / height, 0.0, 1.0);
    return static_cast<int>(std::lround(scale_value(bounds.scale, bounds.first, bounds.second, fraction)));
}

void Arrangement::paint_automation(juce::Graphics& g, const Palette& p, const Track& track, int lane) const {
    if (track_height(lane) < 20) return;
    const auto dragging = automation_drag && automation_drag->track == track.id && automation_drag->band < 0;
    paint_envelope(g, p, track, dragging ? automation_drag->target : automation_target(track), overlay_box(lane), true);
}

// UX-005: each automation lane has its own band below the track, with a scale and the parameter name in the header.
void Arrangement::paint_bands(juce::Graphics& g, const Palette& p, const Track& track, int lane) const {
    const auto& bands = bands_of(lane);
    for (std::size_t i = 0; i < bands.size(); ++i) {
        const auto box = band_box(lane, i);
        if (box.top + box.height < lane_top() || box.top > getHeight()) continue;
        paint_envelope(g, p, track, bands[i], box, false);
        g.setColour(p.line);
        g.drawHorizontalLine(box.top + box.height - 1, 0.0f, static_cast<float>(getWidth() - header_width));
    }
}

void Arrangement::paint_band_headers(juce::Graphics& g, const Palette& p, const Track& track, int lane) const {
    const auto& bands = bands_of(lane);
    for (std::size_t i = 0; i < bands.size(); ++i) {
        const auto box = band_box(lane, i);
        const auto bounds = automation_bounds(track, bands[i]);
        g.setColour(p.panel.interpolatedWith(track_colour(track.id.value), 0.08f));
        g.fillRect(0, box.top, header_width - 1, box.height);
        g.setColour(track_colour(track.id.value).withAlpha(0.6f));
        g.fillRect(0, box.top, 5, box.height - 1);
        text(g, automation_label(track, bands[i]), {14, box.top + 4, header_width - 24, 16}, p.ink, 12, true);
        const auto* descriptor = automation_descriptor(track, bands[i]);
        const auto scale = [&](int value) {
            if (descriptor && descriptor->scale != ParameterScale::normalized)
                return quantity_text(*descriptor, automation_decode(*descriptor, value));
            if (bands[i].slot.value == 0 && bands[i].parameter == "gain")
                return value <= min_gain ? juce::String("-inf dB") : juce::String(value / 100.0, 1) + " dB";
            if (bands[i].slot.value == 0 && bands[i].parameter == "pan")
                return value == 0 ? juce::String("C") : juce::String(value < 0 ? "L" : "R") + juce::String(std::abs(value) / 10);
            return juce::String(100.0 * (value - bounds.first) / std::max(1, bounds.second - bounds.first), 0) + "%";
        };
        text(g, scale(bounds.second) + "  /  " + scale(bounds.first), {14, box.top + 22, header_width - 24, 14}, p.muted, 11);
        g.setColour(p.line);
        g.drawHorizontalLine(box.top + box.height - 1, 0.0f, static_cast<float>(header_width));
    }
}

void Arrangement::paint_envelope(juce::Graphics& g, const Palette& p, const Track& track, const AutomationTarget& target,
                                 EnvelopeBox box, bool label) const {
    const auto top = box.top;
    const auto bounds = automation_bounds(track, target);
    const auto* stored = find_automation(track, target);
    const bool dragged = automation_drag && automation_drag->track == track.id && automation_drag->target == target;
    const auto points = dragged ? automation_drag->points : stored ? stored->points : std::vector<AutomationPoint>{};
    const auto width = static_cast<float>(getWidth() - header_width);
    g.setColour(p.well.withAlpha(label ? 0.45f : 0.85f));
    g.fillRect(0.0f, static_cast<float>(top), width, static_cast<float>(box.height - 1));
    const auto colour = label ? p.accent : track_colour(track.id.value).brighter(0.3f);
    if (label) text(g, automation_label(track, target), {6, top + 2, 220, 14}, p.muted, 11, true);
    if (points.empty()) {
        // No lane yet: a dashed line at the static value.
        const auto y = automation_y(automation_default(track, target), bounds, box);
        const float dashes[]{5.0f, 4.0f};
        g.setColour(colour.withAlpha(0.6f));
        g.drawDashedLine({0.0f, y, width, y}, dashes, 2, 1.5f);
        return;
    }
    juce::Path path;
    const auto x_of = [&](const AutomationPoint& point) { return static_cast<float>(timeline.x(point.at.value)); };
    path.startNewSubPath(0.0f, automation_y(points.front().value, bounds, box));
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto x = x_of(points[i]), y = automation_y(points[i].value, bounds, box);
        path.lineTo(std::max(0.0f, x), y);
        if (!points[i].curve || i + 1 == points.size()) continue;
        const auto next_x = x_of(points[i + 1]), next_y = automation_y(points[i + 1].value, bounds, box);
        if (next_x <= 0 || x >= width) continue;
        const auto pieces = juce::jlimit(4, 64, static_cast<int>((next_x - x) / 4));
        for (int piece = 1; piece < pieces; ++piece) {
            const auto t = static_cast<float>(piece) / static_cast<float>(pieces);
            const auto at = x + t * (next_x - x);
            if (at > 0) path.lineTo(at, y + static_cast<float>(automation_progress(points[i].curve, t)) * (next_y - y));
        }
    }
    path.lineTo(width, automation_y(points.back().value, bounds, box));
    if (!label) {
        // A lane fills below its envelope so the level reads at a glance.
        juce::Path area(path);
        area.lineTo(width, static_cast<float>(top + box.height - 1));
        area.lineTo(0.0f, static_cast<float>(top + box.height - 1));
        area.closeSubPath();
        g.setColour(colour.withAlpha(0.16f));
        g.fillPath(area);
    }
    g.setColour(colour);
    g.strokePath(path, juce::PathStrokeType(2.0f));
    for (const auto& point : points) {
        const auto x = x_of(point);
        if (x < -point_radius || x > width + point_radius) continue;
        const auto y = automation_y(point.value, bounds, box);
        g.setColour(p.panel);
        g.fillEllipse(x - point_radius, y - point_radius, 2.0f * point_radius, 2.0f * point_radius);
        g.setColour(colour);
        g.drawEllipse(x - point_radius, y - point_radius, 2.0f * point_radius, 2.0f * point_radius, 1.5f);
    }
}

void Arrangement::automation_mouse(const juce::MouseEvent& e, const Track& track, int lane, int band) {
    const auto& bands = bands_of(lane);
    if (band >= static_cast<int>(bands.size())) return;
    if (e.mods.isPopupMenu()) {
        if (band >= 0) automation_targets[track.id.value] = bands[static_cast<std::size_t>(band)];
        automation_menu(track, e.getPosition());
        return;
    }
    // Read the row geometry before selecting the track: publishing the selection may relayout the workspace.
    const auto target = band >= 0 ? bands[static_cast<std::size_t>(band)] : automation_target(track);
    const auto box = band >= 0 ? band_box(lane, static_cast<std::size_t>(band)) : overlay_box(lane);
    const auto bounds = automation_bounds(track, target);
    const auto clicked = automation_value_at(e.y, bounds, box);
    const auto* stored = find_automation(track, target);
    auto points = stored ? stored->points : std::vector<AutomationPoint>{};
    const auto x = e.x - header_width;
    std::optional<std::size_t> hit;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto dx = timeline.x(points[i].at.value) - x;
        const auto dy = automation_y(points[i].value, bounds, box) - static_cast<float>(e.y);
        if (dx * dx + dy * dy <= 49.0f) hit = i;
    }
    if (state.selection.track != track.id || !state.selection.clips.empty() || !state.selection.regions.empty()) {
        state.selection.choose(track.id, {}, false);
        state.publish();
    }
    if (e.getNumberOfClicks() > 1) {
        if (!hit) return;
        points.erase(points.begin() + static_cast<std::ptrdiff_t>(*hit));
        perform([&] {
            const Command command = SetAutomation{track.id.value, target.slot, target.parameter, points};
            state.commit(std::span(&command, 1), state.view.revision);
        });
        return;
    }
    if (!hit && e.mods.isShiftDown()) {
        // Shift+drag bends the segment under the mouse.
        const auto next = std::ranges::upper_bound(points, timeline.tick(x), {}, [](const AutomationPoint& p) { return p.at.value; });
        if (next == points.begin() || next == points.end()) return;
        const auto index = static_cast<std::size_t>(next - points.begin()) - 1;
        const auto curve = points[index].curve;
        automation_drag = AutomationDrag{state.view.revision, state.generation, track.id, target, std::move(points), index, false, band,
                                         std::pair{e.y, curve}};
        return;
    }
    if (!hit) {
        const auto raw = timeline.tick(x);
        const auto tick = std::clamp<std::int64_t>(e.mods.isAltDown() ? raw : snapped(raw), 0, max_tick - 1);
        auto value = clicked;
        if (target.slot.value == 0 && target.parameter == "gain" && value <= bounds.first) value = silent_gain;
        points.push_back({{tick}, value});
        points = sorted(std::move(points));
        hit = static_cast<std::size_t>(std::ranges::find(points, Tick{tick}, &AutomationPoint::at) - points.begin());
    }
    // A new point commits on release even without movement.
    const bool added = points.size() != (stored ? stored->points.size() : 0);
    automation_drag = AutomationDrag{state.view.revision, state.generation, track.id, target, std::move(points), *hit, added, band};
    repaint();
}

void Arrangement::automation_move(const juce::MouseEvent& e) {
    auto& d = *automation_drag;
    if (d.generation != state.generation || d.base != state.view.revision) { cancel(); return; }
    const auto& tracks = state.view.project->tracks;
    const auto track = std::ranges::find(tracks, d.track, &Track::id);
    if (track == tracks.end()) { cancel(); return; }
    if (d.bend) {
        // The segment follows the mouse: up lifts its middle, down lowers it.
        const auto rising = d.points[d.index + 1].value >= d.points[d.index].value;
        const auto moved = (e.y - d.bend->first) * (rising ? 1 : -1);
        d.points[d.index].curve = juce::jlimit(-automation_curve_limit, automation_curve_limit, d.bend->second + moved);
        d.changed = true;
        repaint();
        return;
    }
    const auto lane = static_cast<int>(track - tracks.begin());
    const auto bounds = automation_bounds(*track, d.target);
    const auto raw = timeline.tick(e.x - header_width);
    auto tick = e.mods.isAltDown() ? raw : snapped(raw);
    // Keep the point between its neighbours.
    const auto lower = d.index > 0 ? d.points[d.index - 1].at.value + 1 : std::int64_t{};
    const auto upper = d.index + 1 < d.points.size() ? d.points[d.index + 1].at.value - 1 : max_tick - 1;
    tick = std::clamp(tick, lower, std::max(lower, upper));
    const auto box = d.band >= 0 && static_cast<std::size_t>(d.band) < bands_of(lane).size()
        ? band_box(lane, static_cast<std::size_t>(d.band)) : overlay_box(lane);
    auto value = automation_value_at(e.y, bounds, box);
    if (d.target.slot.value == 0 && d.target.parameter == "gain" && value <= bounds.first) value = silent_gain;
    d.points[d.index].at = {tick};
    d.points[d.index].value = value;
    d.changed = true;
    repaint();
}

void Arrangement::automation_release() {
    auto d = std::move(*automation_drag);
    cancel();
    if (!d.changed || d.generation != state.generation) return;
    perform([&] {
        const Command command = SetAutomation{d.track.value, d.target.slot, d.target.parameter, d.points};
        state.commit(std::span(&command, 1), d.base);
    });
}

void Arrangement::repeat_automation(TrackId track, const AutomationTarget& target, std::pair<Tick, Tick> range, std::uint32_t times,
                                    Revision revision, std::uint64_t generation) {
    if (state.generation != generation || state.view.revision != revision) return;
    perform([&] {
        const Command command = RepeatAutomationRange{track.value, target.slot, target.parameter, range.first, range.second, times};
        state.commit(std::span(&command, 1), revision);
    });
}

void Arrangement::automation_menu(const Track& track, juce::Point<int>) {
    juce::PopupMenu m;
    std::vector<AutomationTarget> targets{{{}, "gain"}, {{}, "pan"}};
    const auto current = automation_target(track);
    const auto has = [&](const AutomationTarget& target) { return find_automation(track, target) != nullptr; };
    const auto label = [&](const AutomationTarget& target) {
        return automation_label(track, target) + (has(target) ? "  *" : "");
    };
    m.addSectionHeader("Show automation for");
    m.addItem(1, label(targets[0]), true, current.slot.value == 0 && current.parameter == "gain");
    m.addItem(2, label(targets[1]), true, current.slot.value == 0 && current.parameter == "pan");
    for (const auto& slot : track.inserts) {
        if (slot.state.type.empty()) continue;
        const auto* provider = state.devices.processor_effect(slot.type);
        if (!provider) continue;
        juce::PopupMenu sub;
        for (const auto& descriptor : provider->parameters) {
            if (descriptor.kind != ParameterKind::continuous || !descriptor.automatable) continue;
            AutomationTarget target{slot.id, std::string(descriptor.id)};
            targets.push_back(target);
            const auto id = static_cast<int>(targets.size());
            sub.addItem(id, juce::String(std::string(descriptor.label)) + (has(target) ? "  *" : ""), true,
                        current.slot == slot.id && current.parameter == descriptor.id);
        }
        if (sub.getNumItems() > 0) m.addSubMenu(juce::String(std::string(provider->name)), sub);
    }
    m.addSeparator();
    const auto clear_id = static_cast<int>(targets.size()) + 1;
    m.addItem(clear_id, "Clear " + automation_label(track, current) + " Automation", has(current));
    // Copies the shape inside the time selection, one or more times, right after it.
    static constexpr std::array<std::uint32_t, 10> copies{1, 2, 3, 4, 7, 8, 15, 16, 31, 32};
    juce::PopupMenu repeats;
    for (std::size_t i = 0; i < copies.size(); ++i)
        repeats.addItem(clear_id + 1 + static_cast<int>(i), copies[i] == 1 ? "Once" : juce::String(copies[i]) + " times");
    m.addSubMenu("Repeat Time Selection", repeats, has(current) && time_selection.has_value());
    const auto selection = time_selection;
    const auto guard = juce::Component::SafePointer<Arrangement>(this);
    const auto revision = state.view.revision;
    const auto generation = state.generation;
    const auto id = track.id;
    m.showMenuAsync({}, [guard, targets, current, clear_id, selection, id, revision, generation](int result) {
        if (!guard || result <= 0) return;
        if (result == clear_id) {
            if (guard->state.generation != generation || guard->state.view.revision != revision) return;
            guard->perform([&] {
                const Command command = SetAutomation{id.value, current.slot, current.parameter, {}};
                guard->state.commit(std::span(&command, 1), revision);
            });
            return;
        }
        if (result > clear_id) {
            if (selection) guard->repeat_automation(id, current, *selection, copies[static_cast<std::size_t>(result - clear_id - 1)],
                                                    revision, generation);
            return;
        }
        guard->choose_automation_target(id, targets[static_cast<std::size_t>(result - 1)]);
        guard->repaint();
    });
}

} // namespace kj::ui
