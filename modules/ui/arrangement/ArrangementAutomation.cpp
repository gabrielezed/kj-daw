// AUTO-001 automation envelopes drawn over the arrangement rows. In automation mode a click adds
// a breakpoint and drags it, a double-click removes one, and a right-click chooses the parameter.
#include "Arrangement.hpp"
#include "../inspector/DeviceControl.hpp"

namespace kj::ui {
namespace {
constexpr int point_radius = 4;
constexpr int envelope_margin = 6;

const Automation* find_automation(const Arrangement::AutomationChannel& channel, const Arrangement::AutomationTarget& target) {
    const auto found = std::ranges::find_if(channel.automation, [&](const Automation& lane) {
        return lane.slot == target.slot && lane.parameter == target.parameter;
    });
    return found == channel.automation.end() ? nullptr : &*found;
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
juce::String level_text(int value) {
    return value <= min_gain ? juce::String("-inf dB") : juce::String(value / 100.0, 1) + " dB";
}

juce::Colour channel_colour(const Arrangement::AutomationChannel& channel, const Palette& p) {
    return channel.track ? track_colour(channel.id) : channel.id ? p.focus : p.accent;
}
} // namespace

Arrangement::AutomationChannel::AutomationChannel(const Track& owner)
    : id(owner.id.value), name(owner.name), inserts(owner.inserts), automation(owner.automation), instrument(&owner.instrument),
      gain(owner.mix.gain), pan(owner.mix.pan), track(true) {}
Arrangement::AutomationChannel::AutomationChannel(const Group& owner)
    : id(owner.id.value), name(owner.name), inserts(owner.inserts), automation(owner.automation), gain(owner.gain) {}
Arrangement::AutomationChannel::AutomationChannel(const Project& owner)
    : name("Master"), inserts(owner.master_inserts), automation(owner.master_automation), gain(owner.master_gain) {}

std::optional<Arrangement::AutomationChannel> Arrangement::automation_channel(std::uint64_t id) const {
    const auto& project = *state.view.project;
    if (!id) return AutomationChannel(project);
    if (const auto track = std::ranges::find(project.tracks, TrackId{id}, &Track::id); track != project.tracks.end())
        return AutomationChannel(*track);
    if (const auto group = std::ranges::find(project.groups, GroupId{id}, &Group::id); group != project.groups.end())
        return AutomationChannel(*group);
    return {};
}

void Arrangement::reveal_automation(std::uint64_t channel) {
    set_automation_lanes(true);
    const auto& tracks = state.view.project->tracks;
    if (channel && std::ranges::find(tracks, TrackId{channel}, &Track::id) != tracks.end()) {
        reveal({channel});
        return;
    }
    const auto& buses = bus_bands();
    const auto found = std::ranges::find(buses, channel, &BusBand::channel);
    if (found == buses.end()) return;
    const auto top = bus_box(static_cast<std::size_t>(found - buses.begin())).top;
    scroll_y += std::min(0, top - lane_top()) + std::max(0, top + band_height - getHeight());
    viewport_changed();
}

juce::String Arrangement::automation_text(const AutomationChannel& channel, const AutomationTarget& target, int value) const {
    if (target.slot.value == 0 && target.parameter == "gain") return level_text(value);
    if (target.slot.value == 0 && target.parameter == "pan")
        return value == 0 ? juce::String("C") : juce::String(value < 0 ? "L" : "R") + juce::String(std::abs(value) / 10);
    if (const auto* descriptor = automation_descriptor(channel, target); descriptor && descriptor->scale != ParameterScale::normalized)
        return quantity_text(*descriptor, automation_decode(*descriptor, value));
    const auto bounds = automation_bounds(channel, target);
    return juce::String(100.0 * (value - bounds.first) / std::max(1, bounds.second - bounds.first), 0) + "%";
}

Arrangement::AutomationTarget Arrangement::automation_target(const AutomationChannel& channel) const {
    const auto found = automation_targets.find(channel.id);
    if (found == automation_targets.end()) return {};
    Automation probe{found->second.slot, found->second.parameter, {}};
    if (!automation_range(channel.inserts, channel.track, probe)) return {};
    return found->second;
}

const ParameterDescriptor* Arrangement::automation_descriptor(const AutomationChannel& channel, const AutomationTarget& target) const {
    std::span<const ParameterDescriptor> parameters;
    auto id = std::string_view(target.parameter);
    if (const auto driven = instrument_parameter(target.slot, target.parameter); !driven.empty()) {
        const auto* provider = channel.instrument ? state.devices.resolve(*channel.instrument) : nullptr;
        if (provider) parameters = provider->parameters;
        id = driven;
    } else {
        const auto slot = std::ranges::find(channel.inserts, target.slot, &Insert::id);
        const auto* provider = target.slot.value == 0 || slot == channel.inserts.end() ? nullptr : state.devices.processor_effect(slot->type);
        if (provider) parameters = provider->parameters;
    }
    const auto found = std::ranges::find(parameters, id, &ParameterDescriptor::id);
    return found == parameters.end() ? nullptr : &*found;
}

Arrangement::AutomationBounds Arrangement::automation_bounds(const AutomationChannel& channel, const AutomationTarget& target) const {
    if (const auto* descriptor = automation_descriptor(channel, target))
        return {automation_encode(*descriptor, descriptor->minimum), automation_encode(*descriptor, descriptor->maximum),
                descriptor->scale};
    if (target.slot.value != 0 || !instrument_parameter(target.slot, target.parameter).empty()) return {0, automation_normalized};
    if (target.parameter == "pan") return {-pan_limit, pan_limit};
    // Show gain from -60 dB; dragging to the bottom edge writes silence.
    return {min_gain, max_gain};
}

int Arrangement::automation_default(const AutomationChannel& channel, const AutomationTarget& target) const {
    const auto driven = instrument_parameter(target.slot, target.parameter);
    if (target.slot.value == 0 && driven.empty()) return target.parameter == "pan" ? channel.pan : channel.gain;
    const auto* descriptor = automation_descriptor(channel, target);
    if (!descriptor) return automation_normalized / 2;
    const auto& device = driven.empty() ? std::ranges::find(channel.inserts, target.slot, &Insert::id)->state : *channel.instrument;
    const auto* stored = device_value(device, descriptor->id);
    return automation_encode(*descriptor, std::visit([](auto item) { return static_cast<double>(item); },
                                                     stored ? *stored : descriptor->initial));
}

juce::String Arrangement::automation_label(const AutomationChannel& channel, const AutomationTarget& target) const {
    if (const auto driven = instrument_parameter(target.slot, target.parameter); !driven.empty()) {
        const auto* provider = channel.instrument ? state.devices.resolve(*channel.instrument) : nullptr;
        const auto* descriptor = automation_descriptor(channel, target);
        return juce::String(std::string(provider ? provider->name : "Instrument")) + ": " +
               juce::String(std::string(descriptor ? descriptor->label : driven));
    }
    if (target.slot.value == 0) return target.parameter == "pan" ? "Pan" : "Volume";
    const auto slot = std::ranges::find(channel.inserts, target.slot, &Insert::id);
    juce::String name = target.parameter;
    if (slot != channel.inserts.end()) {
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
    const auto dragging = automation_drag && automation_drag->channel == track.id.value && !automation_drag->band;
    paint_envelope(g, p, track, dragging ? automation_drag->target : automation_target(track), overlay_box(lane), true);
}

// UX-005: each automation lane has its own band below the track, with a scale and the parameter name in the header.
// Group and master lanes follow the last track.
void Arrangement::paint_band(juce::Graphics& g, const Palette& p, const AutomationChannel& channel,
                             const AutomationTarget& target, EnvelopeBox box) const {
    if (box.top + box.height < lane_top() || box.top > getHeight()) return;
    paint_envelope(g, p, channel, target, box, false);
    g.setColour(p.line);
    g.drawHorizontalLine(box.top + box.height - 1, 0.0f, static_cast<float>(getWidth() - header_width));
}

void Arrangement::paint_band_header(juce::Graphics& g, const Palette& p, const AutomationChannel& channel,
                                    const AutomationTarget& target, EnvelopeBox box) const {
    if (box.top + box.height < lane_top() || box.top > getHeight()) return;
    const auto bounds = automation_bounds(channel, target);
    const auto colour = channel_colour(channel, p);
    g.setColour(p.panel.interpolatedWith(colour, 0.08f));
    g.fillRect(0, box.top, header_width - 1, box.height);
    g.setColour(colour.withAlpha(0.6f));
    g.fillRect(0, box.top, 5, box.height - 1);
    const auto* stored = find_automation(channel, target);
    // The value at the playhead, beside a LED that is lit when the lane holds points.
    const int value = stored ? static_cast<int>(std::lround(automation_value(*stored, playhead, bounds.scale, bounds.first, bounds.second))) : automation_default(channel, target);
    g.setColour(stored ? p.meter : p.line);
    g.fillEllipse(static_cast<float>(header_width - 18), static_cast<float>(box.top + 9), 7.0f, 7.0f);
    text(g, (channel.track ? juce::String() : juce::String(channel.name) + ": ") + automation_label(channel, target),
         {14, box.top + 4, header_width - 38, 16}, p.ink, 12, true);
    text(g, automation_text(channel, target, bounds.second) + "  /  " + automation_text(channel, target, bounds.first),
         {14, box.top + 28, header_width - 90, 14}, p.muted, 11);
    text(g, automation_text(channel, target, value), {header_width - 78, box.top + 26, 68, 17}, stored ? p.ink : p.muted, 13, true,
         juce::Justification::centredRight);
    g.setColour(p.line);
    g.drawHorizontalLine(box.top + box.height - 1, 0.0f, static_cast<float>(header_width));
}

void Arrangement::paint_envelope(juce::Graphics& g, const Palette& p, const AutomationChannel& channel, const AutomationTarget& target,
                                 EnvelopeBox box, bool label) const {
    const auto top = box.top;
    const auto bounds = automation_bounds(channel, target);
    const auto* stored = find_automation(channel, target);
    const bool dragged = automation_drag && automation_drag->channel == channel.id && automation_drag->target == target;
    const auto points = dragged ? automation_drag->points : stored ? stored->points : std::vector<AutomationPoint>{};
    const auto width = static_cast<float>(getWidth() - header_width);
    g.setColour(p.well.withAlpha(label ? 0.45f : 0.85f));
    g.fillRect(0.0f, static_cast<float>(top), width, static_cast<float>(box.height - 1));
    const auto colour = label ? p.accent : channel_colour(channel, p).brighter(0.3f);
    if (label) text(g, automation_label(channel, target), {6, top + 2, 220, 14}, p.muted, 11, true);
    if (points.empty()) {
        // No lane yet: a dashed line at the static value.
        const auto y = automation_y(automation_default(channel, target), bounds, box);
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
    if (dragged) {
        // The value of the point being placed.
        const auto& point = points[automation_drag->index];
        const auto x = std::clamp(static_cast<int>(x_of(point)) + 8, 0, std::max(0, static_cast<int>(width) - 64));
        const auto y = std::clamp(static_cast<int>(automation_y(point.value, bounds, box)) - 18, top, top + std::max(0, box.height - 17));
        g.setColour(p.panel);
        g.fillRoundedRectangle(static_cast<float>(x), static_cast<float>(y), 62.0f, 16.0f, 3.0f);
        text(g, automation_text(channel, target, point.value), {x, y, 62, 16}, p.ink, 11, true, juce::Justification::centred);
    }
}

void Arrangement::automation_mouse(const juce::MouseEvent& e, const AutomationChannel& owner, const AutomationTarget& lane_target,
                                   EnvelopeBox box, bool band) {
    // Own the target and look the channel up in the current project: the caller's band list may be rebuilt below.
    const auto target = lane_target;
    const auto channel = owner;
    if (e.mods.isPopupMenu()) {
        if (band) automation_targets[channel.id] = target;
        automation_menu(channel, e.getPosition());
        return;
    }
    const auto bounds = automation_bounds(channel, target);
    const auto clicked = automation_value_at(e.y, bounds, box);
    const auto* stored = find_automation(channel, target);
    auto points = stored ? stored->points : std::vector<AutomationPoint>{};
    const auto x = e.x - header_width;
    std::optional<std::size_t> hit;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto dx = timeline.x(points[i].at.value) - x;
        const auto dy = automation_y(points[i].value, bounds, box) - static_cast<float>(e.y);
        if (dx * dx + dy * dy <= 49.0f) hit = i;
    }
    if (channel.track && (state.selection.track != TrackId{channel.id} || !state.selection.clips.empty() || !state.selection.regions.empty())) {
        state.selection.choose({channel.id}, {}, false);
        state.publish();
    }
    if (e.getNumberOfClicks() > 1) {
        if (!hit) return;
        points.erase(points.begin() + static_cast<std::ptrdiff_t>(*hit));
        perform([&] {
            const Command command = SetAutomation{channel.id, target.slot, target.parameter, points};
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
        automation_drag = AutomationDrag{state.view.revision, state.generation, channel.id, target, std::move(points), index, false, band,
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
    automation_drag = AutomationDrag{state.view.revision, state.generation, channel.id, target, std::move(points), *hit, added, band};
    repaint();
}

std::optional<Arrangement::EnvelopeBox> Arrangement::automation_box(const AutomationDrag& d) const {
    const auto& buses = bus_bands();
    for (std::size_t i = 0; i < buses.size(); ++i)
        if (buses[i].channel == d.channel && buses[i].target == d.target) return bus_box(i);
    const auto& tracks = state.view.project->tracks;
    const auto track = std::ranges::find(tracks, TrackId{d.channel}, &Track::id);
    if (track == tracks.end()) return {};
    const auto lane = static_cast<int>(track - tracks.begin());
    if (!d.band) return overlay_box(lane);
    const auto& bands = bands_of(lane);
    const auto found = std::ranges::find(bands, d.target);
    if (found == bands.end()) return {};
    return band_box(lane, static_cast<std::size_t>(found - bands.begin()));
}

void Arrangement::automation_move(const juce::MouseEvent& e) {
    auto& d = *automation_drag;
    if (d.generation != state.generation || d.base != state.view.revision) { cancel(); return; }
    const auto channel = automation_channel(d.channel);
    const auto box = automation_box(d);
    if (!channel || !box) { cancel(); return; }
    if (d.bend) {
        // The segment follows the mouse: up lifts its middle, down lowers it.
        const auto rising = d.points[d.index + 1].value >= d.points[d.index].value;
        const auto moved = (e.y - d.bend->first) * (rising ? 1 : -1);
        d.points[d.index].curve = juce::jlimit(-automation_curve_limit, automation_curve_limit, d.bend->second + moved);
        d.changed = true;
        repaint();
        return;
    }
    const auto bounds = automation_bounds(*channel, d.target);
    const auto raw = timeline.tick(e.x - header_width);
    auto tick = e.mods.isAltDown() ? raw : snapped(raw);
    // Keep the point between its neighbours.
    const auto lower = d.index > 0 ? d.points[d.index - 1].at.value + 1 : std::int64_t{};
    const auto upper = d.index + 1 < d.points.size() ? d.points[d.index + 1].at.value - 1 : max_tick - 1;
    tick = std::clamp(tick, lower, std::max(lower, upper));
    auto value = automation_value_at(e.y, bounds, *box);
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
        const Command command = SetAutomation{d.channel, d.target.slot, d.target.parameter, d.points};
        state.commit(std::span(&command, 1), d.base);
    });
}

void Arrangement::repeat_automation(std::uint64_t channel, const AutomationTarget& target, std::pair<Tick, Tick> range, std::uint32_t times,
                                    Revision revision, std::uint64_t generation) {
    if (state.generation != generation || state.view.revision != revision) return;
    perform([&] {
        const Command command = RepeatAutomationRange{channel, target.slot, target.parameter, range.first, range.second, times};
        state.commit(std::span(&command, 1), revision);
    });
}

void Arrangement::automation_menu(const AutomationChannel& channel, juce::Point<int>) {
    juce::PopupMenu m;
    std::vector<AutomationTarget> targets{{{}, "gain"}};
    if (channel.track) targets.push_back({{}, "pan"});
    const auto current = automation_target(channel);
    const auto has = [&](const AutomationTarget& target) { return find_automation(channel, target) != nullptr; };
    const auto label = [&](const AutomationTarget& target) {
        return automation_label(channel, target) + (has(target) ? "  *" : "");
    };
    m.addSectionHeader("Show automation for");
    m.addItem(1, label(targets[0]), true, current.slot.value == 0 && current.parameter == "gain");
    if (channel.track) m.addItem(2, label(targets[1]), true, current.slot.value == 0 && current.parameter == "pan");
    if (const auto* provider = channel.instrument ? state.devices.resolve(*channel.instrument) : nullptr) {
        juce::PopupMenu sub;
        for (const auto& descriptor : provider->parameters) {
            if (!automatable_instrument_parameter(*provider, descriptor)) continue;
            AutomationTarget target{{}, std::string(instrument_lane_prefix) + std::string(descriptor.id)};
            targets.push_back(target);
            sub.addItem(static_cast<int>(targets.size()),
                        juce::String(std::string(descriptor.label)) + (descriptor.response == ParameterResponse::note ? " (each note)" : "") +
                            (has(target) ? "  *" : ""), true, current == target);
        }
        if (sub.getNumItems() > 0) m.addSubMenu(juce::String(std::string(provider->name)), sub);
    }
    for (const auto& slot : channel.inserts) {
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
    m.addItem(clear_id, "Clear " + automation_label(channel, current) + " Automation", has(current));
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
    const auto id = channel.id;
    m.showMenuAsync({}, [guard, targets, current, clear_id, selection, id, revision, generation](int result) {
        if (!guard || result <= 0) return;
        if (result == clear_id) {
            if (guard->state.generation != generation || guard->state.view.revision != revision) return;
            guard->perform([&] {
                const Command command = SetAutomation{id, current.slot, current.parameter, {}};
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
