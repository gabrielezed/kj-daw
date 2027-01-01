#pragma once

#include "../components/LampButton.hpp"
#include "../components/ChainPower.hpp"
#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"
#include "ItemProperties.hpp"
#include "RepeatPanel.hpp"
#include "PartVariants.hpp"
#include "VariantSwitch.hpp"

#include <kj/item_instrument.hpp>
#include <kj/playback.hpp>
#include <map>
#include <numbers>
#include <optional>

namespace kj::ui {

// The inputs of a track as a musician counts them.
inline juce::String input_label(const TrackInput& input) {
    if (!input.first) return "No input";
    return "In " + juce::String(input.first) + (input.channels == 2 ? "+" + juce::String(input.first + 1) : juce::String());
}

class Arrangement final : public juce::Component {
public:
    Arrangement(WorkspaceState& model, Theme& theme) : state(model), theme(theme) {
        setTitle("Arrangement timeline");
        setDescription("Double-click an empty lane to add a clip. Drag clips or their right edges. Use the Edit menu for keyboard actions.");
        setWantsKeyboardFocus(true);
        setMouseClickGrabsKeyboardFocus(true);
    }

    std::function<void(TrackId, int)> create_track;
    void reveal(TrackId id) {
        const auto& tracks = state.view.project->tracks;
        const auto it = std::ranges::find(tracks, id, &Track::id);
        if (it == tracks.end()) return;
        // Open any collapsed or compact folder that hides the track.
        bool opened = false;
        for (auto parent = it->parent; parent.value;) {
            opened = folders.erase(parent.value) > 0 || opened;
            const auto owner = std::ranges::find(tracks, parent, &Track::id);
            parent = owner == tracks.end() ? TrackId{} : owner->parent;
        }
        if (opened) ++layout_version;
        const auto index = static_cast<int>(it - tracks.begin());
        const auto y = row(index);
        scroll_y += std::min(0, y - lane_top()) + std::max(0, y + track_height(index) - getHeight());
        viewport_changed();
    }
    std::optional<int> index_of(TrackId id) const {
        const auto& tracks = state.view.project->tracks;
        const auto it = std::ranges::find(tracks, id, &Track::id);
        return it == tracks.end() ? std::nullopt : std::optional(static_cast<int>(it - tracks.begin()));
    }
    // Top of a track's row in component coordinates, after reveal() when it may be scrolled away.
    std::optional<int> row_of(TrackId id) const {
        const auto& tracks = state.view.project->tracks;
        const auto it = std::ranges::find(tracks, id, &Track::id);
        if (it == tracks.end()) return {};
        return row(static_cast<int>(it - tracks.begin()));
    }
    // Top of the first automation lane of a group, or of the master (ID 0), while lanes are shown.
    std::optional<int> bus_lane_of(std::uint64_t channel) const {
        const auto& buses = bus_bands();
        const auto found = std::ranges::find(buses, channel, &BusBand::channel);
        if (found == buses.end()) return {};
        return bus_box(static_cast<std::size_t>(found - buses.begin())).top;
    }
    // The track whose header or lane is at a height, if any.
    std::optional<TrackId> track_at(int y) const {
        const auto& tracks = state.view.project->tracks;
        const auto lane = y < lane_top() ? -1 : lane_at(y);
        if (lane < 0 || lane >= static_cast<int>(tracks.size()) || bus_at(y)) return {};
        return tracks[static_cast<std::size_t>(lane)].id;
    }
    // The visible part of a track, with its header.
    juce::Rectangle<int> track_area(TrackId id) const {
        const auto top = row_of(id);
        if (!top) return {};
        const auto& tracks = state.view.project->tracks;
        const auto index = static_cast<int>(std::ranges::find(tracks, id, &Track::id) - tracks.begin());
        return juce::Rectangle<int>(0, *top, getWidth(), track_height(index)).getIntersection(getLocalBounds().withTop(lane_top()));
    }
    // Where an item on a new track would lie. New tracks go below the others, perhaps out of view.
    juce::Rectangle<int> new_item_area(Tick start, std::uint64_t frames, unsigned rate) const {
        const auto x = header_width + timeline.x(start.value);
        const auto width = frames && rate ? timeline.x(region_end_tick(start, frames, rate).value) - timeline.x(start.value) : 120.0;
        const auto y = std::clamp(lane_top() + offsets().back() - scroll_y, lane_top(), std::max(lane_top(), getHeight() - lane_height));
        const auto left = std::clamp(static_cast<double>(x), static_cast<double>(header_width), static_cast<double>(getWidth()));
        return juce::Rectangle<double>::leftTopRightBottom(left, y, std::clamp(x + std::max(width, 8.0), left + 8, static_cast<double>(getWidth()) + 8), y + lane_height).toNearestInt();
    }
    int lanes_top() const { return lane_top(); }
    std::function<void(Tick)> seek;
    std::function<void(const juce::String&)> report;
    std::function<void(const Command&, const juce::String& now, const juce::String& other)> compare; // What plays beside another version.
    std::function<void(const juce::String&)> notice; // What was done, without asking for attention.
    std::function<void()> pianoOpened;
    std::function<void()> rackOpened;
    std::function<void(Tick)> placePattern;
    std::function<void(juce::Point<int>)> properties;
    std::function<void()> split;
    std::function<void()> show_relations; // Of the selected track.
    std::function<void(TrackId, bool items)> render_audio; // The whole track, or its selected clips and items.
    std::function<void(std::uint64_t)> open_fx;
    // AUDIO-005: arms a track, or opens the list of inputs when it has none or `list` asks for it.
    std::function<void(TrackId, bool list, juce::Component& at)> arm_track;
    std::function<float(unsigned)> input_level; // Of an input, counted from one.
    // The level LEDs of the headers follow the inputs without painting the lanes.
    void refresh_inputs() {
        const auto& tracks = state.view.project->tracks;
        for (int i = first_visible(); i < static_cast<int>(tracks.size()) && row(i) < getHeight(); ++i)
            if (tracks[static_cast<std::size_t>(i)].input.first) repaint(35, row(i) + 42, header_width - 70, 5);
    }
    std::optional<Tick> take_start; // Of the recording that runs, drawn up to the playhead.
    std::optional<Tick> take_end;   // Where a punch or a loop ends.
    bool record_range{};            // The time selection is where the next take goes.
    Timeline timeline;
    std::int64_t snap{ticks_per_quarter / 4};
    Tick playhead{};
    int lane_height{48};
    // Time selection over every track, set by dragging in the ruler. Start is before end.
    std::optional<std::pair<Tick, Tick>> time_selection;
    bool clear_time_selection() {
        if (!time_selection) return false;
        time_selection.reset();
        repaint();
        return true;
    }
    // Workspace-local track layout. A track may override the default height; a folder track can show its
    // descendants at full height, as thin compact rows or not at all.
    enum class Folder { open, compact, collapsed };
    static constexpr int min_track_height = 24, max_track_height = 360, compact_height = 8, header_lane = 34; // Items show a header from this height.
    std::map<std::uint64_t, int> track_heights;
    std::map<std::uint64_t, Folder> folders;
    int track_height(int index) const {
        const auto& o = offsets();
        if (index < 0 || index + 1 >= static_cast<int>(o.size())) return lane_height;
        return layout.heights[static_cast<std::size_t>(index)];
    }
    bool has_children(TrackId id) const {
        return std::ranges::any_of(state.view.project->tracks, [&](const Track& t) { return t.parent == id; });
    }
    Folder folder(TrackId id) const {
        const auto found = folders.find(id.value);
        return found == folders.end() ? Folder::open : found->second;
    }
    // Open -> compact -> collapsed -> open, as REAPER's folder button.
    void cycle_folder(TrackId id) {
        if (!has_children(id)) return;
        const auto next = folder(id) == Folder::open ? Folder::compact : folder(id) == Folder::compact ? Folder::collapsed : Folder::open;
        if (next == Folder::open) folders.erase(id.value);
        else folders[id.value] = next;
        layout_changed();
    }
    // Steps through common heights; the step is relative to the track's current height.
    static int next_height(int current, bool grow) {
        constexpr std::array steps{24, 32, 48, 64, 80, 104, 136, 176, 232, 296, 360};
        if (grow) {
            for (const auto step : steps) if (step > current) return step;
            return max_track_height;
        }
        for (auto it = steps.rbegin(); it != steps.rend(); ++it) if (*it < current) return *it;
        return min_track_height;
    }
    void resize_track(TrackId id, bool grow) {
        const auto& tracks = state.view.project->tracks;
        const auto it = std::ranges::find(tracks, id, &Track::id);
        if (it == tracks.end()) return;
        const auto index = static_cast<int>(it - tracks.begin());
        if (track_height(index) <= compact_height) return;
        set_track_height(id, next_height(track_height(index), grow));
        reveal(id);
    }
    void set_track_height(TrackId id, int height) {
        height = std::clamp(height, min_track_height, max_track_height);
        if (height == lane_height) track_heights.erase(id.value);
        else track_heights[id.value] = height;
        layout_changed();
    }
    void reset_track_heights() {
        track_heights.clear();
        folders.clear();
        layout_changed();
    }
    void layout_changed() {
        ++layout_version;
        viewport_changed();
    }
    bool snap_bars{};
    bool conductor{};
    bool draw{};
    bool show_pattern_lane{};
    bool show_arrangement_playhead{true};
    // AUTO-001: in automation mode every track row shows and edits one envelope.
    bool automation{};
    struct AutomationTarget {
        SlotId slot{};
        std::string parameter{"gain"};
        bool operator==(const AutomationTarget&) const = default;
    };
    // Writes the lane's shape inside `range` again, right after it.
    void repeat_automation(std::uint64_t channel, const AutomationTarget&, std::pair<Tick, Tick> range, std::uint32_t times, Revision,
                           std::uint64_t generation);
    std::map<std::uint64_t, AutomationTarget> automation_targets;
    // UX-005: automation lanes below each track, one per automated parameter, as REAPER and FL Studio show them.
    // Workspace-local presentation: the lanes edit through the same public automation operations.
    bool automation_lanes{};
    static constexpr int band_height = 52;
    void set_automation_lanes(bool value) {
        if (automation_lanes == value) return;
        cancel();
        automation_lanes = value;
        layout_changed();
    }
    // A track, a group or the master (ID 0) as an owner of automation lanes. Borrows from the current project.
    struct AutomationChannel {
        AutomationChannel(const Track&);
        explicit AutomationChannel(const Group&);
        explicit AutomationChannel(const Project&);
        std::uint64_t id{};
        std::string name;
        const std::vector<Insert>& inserts;
        const std::vector<Automation>& automation;
        const DeviceState* instrument{}; // Of a track.
        int gain{}, pan{};
        bool track{};
    };
    // Opens the automation lanes and scrolls to those of one channel.
    void reveal_automation(std::uint64_t channel);
    void choose_automation_target(std::uint64_t channel, AutomationTarget target) {
        automation_targets[channel] = std::move(target);
        layout_changed();
    }
    std::int64_t snapped(std::int64_t tick) const {
        return snap_bars ? state.meter().snap_bar({tick}).value : clamp_tick(snap_to(tick, snap));
    }
    void timing_at_playhead(bool tempo);
    // Adds a named section over the time selection, or over the bar at the play cursor.
    void section_at_playhead();
    // Ctrl+wheel, the zoom buttons and View > Zoom keep the play cursor in place, or centre it when off screen.
    void zoom_at_cursor(double factor) {
        timeline.zoom_at_tick(factor, playhead.value, std::max(1, getWidth() - header_width));
        viewport_changed();
    }
    bool cancel() {
        const bool in_progress = drag.has_value() || height_drag.has_value() || pattern_drag.has_value() || marker_drag.has_value() || track_drag.has_value() || region_drag.has_value() ||
                                 automation_drag.has_value() || marquee.has_value();
        automation_drag.reset();
        marquee.reset();
        height_drag.reset();
        ruler_drag.reset();
        track_drag.reset();
        region_drag.reset();
        drag.reset();
        pattern_drag.reset();
        marker_drag.reset();
        repaint();
        return in_progress;
    }
    void viewport_changed() {
        clamp_scroll();
        const auto& tracks = state.view.project->tracks;
        std::size_t visible = 0;
        for (int i = first_visible(); i < static_cast<int>(tracks.size()) && row(i) < getHeight(); ++i) {
            const auto& track = tracks[static_cast<std::size_t>(i)];
            const auto size = track_height(i);
            const auto y = row(i) + (size - 24) / 2;
            if (size < 26 || y < lane_top() || y + 24 > getHeight()) continue;
            if (visible == switches.size()) {
                auto& pair = switches.emplace_back(std::make_unique<Switches>(theme));
                addChildComponent(pair->fx);
                addChildComponent(pair->arm);
                pair->arm.warns = true;
                pair->arm.pressed = [this, controls = pair.get()](bool list) {
                    if (arm_track) arm_track(controls->id, list, controls->arm);
                };
                pair->fx.onClick = [this, controls = pair.get()] { if (open_fx) open_fx(controls->id.value); };
                addChildComponent(pair->power);
                pair->power.onClick = [this, controls = pair.get()] {
                    const Command command = BypassEffects{controls->id.value, controls->power.getToggleState()};
                    perform([&, base = controls->base] { state.commit(std::span(&command, 1), base); });
                };
                for (auto* button : {&pair->mute, &pair->solo}) {
                    addChildComponent(button);
                    button->onClick = [this, controls = pair.get(), button] {
                        const auto id = controls->id;
                        const auto base = controls->base;
                        const bool next = !button->getToggleState();
                        perform([&] {
                            const Command command = button == &controls->solo ? Command{SetTrackSolo{id, next}}
                                                                               : Command{SetTrackMute{id, next}};
                            state.commit(std::span(&command, 1), base);
                        });
                    };
                }
            }
            auto& pair = *switches[visible++];
            pair.id = track.id;
            pair.base = state.view.revision;
            auto bind = [&](juce::TextButton& button, bool solo, bool enabled, int x) {
                button.setBounds(x, y, 24, 24);
                button.setVisible(true);
                button.setToggleState(enabled, juce::dontSendNotification);
                const auto label = (solo ? "Solo " : "Mute ") + juce::String(track.name);
                button.setTitle(label);
                button.setTooltip(label);
            };
            bind(pair.mute, false, track.mix.mute, header_width - 56);
            bind(pair.solo, true, track.mix.solo, header_width - 29);
            pair.arm.setBounds(header_width - 139, y, 28, 24);
            pair.arm.setVisible(static_cast<bool>(arm_track));
            pair.arm.setToggleState(track.input.armed, juce::dontSendNotification);
            const auto armed = (track.input.armed ? "Disarm " : "Arm ") + juce::String(track.name) + " for recording" +
                               (track.input.first ? "  /  " + input_label(track.input) : juce::String());
            pair.arm.setTitle(armed);
            pair.arm.setTooltip(armed + ". Right-click for the input and monitoring");
            const auto active = std::ranges::distance(sounding(track.inserts, track.effects_bypass));
            pair.fx.setBounds(header_width - 87, y, 28, 24);
            pair.fx.setVisible(true);
            pair.fx.show(track.inserts, track.effects_bypass);
            pair.power.setBounds(header_width - 108, y, 20, 24);
            pair.power.show(juce::String(track.name), track.inserts, track.effects_bypass);
            const auto summary = "FX chain " + juce::String(track.name) + ": " + juce::String(static_cast<int>(active)) + " of " +
                                 juce::String(static_cast<int>(track.inserts.size())) + " active" + (track.effects_bypass ? ", all bypassed" : "");
            pair.fx.setTitle(summary);
            pair.fx.setTooltip(summary);
        }
        for (; visible < switches.size(); ++visible) {
            switches[visible]->mute.setVisible(false);
            switches[visible]->solo.setVisible(false);
            switches[visible]->fx.setVisible(false);
            switches[visible]->arm.setVisible(false);
            switches[visible]->power.setVisible(false);
        }
        repaint();
    }
    void reset() { cancel(); timeline.offset = 0; scroll_y = 0; }

    void paint(juce::Graphics& g) override {
        const auto& p = theme.colors;
        const auto& tracks = state.view.project->tracks;
        g.fillAll(p.well);
        g.setColour(p.panel);
        g.fillRect(0, 0, getWidth(), lane_top());
        g.fillRect(0, 0, header_width, getHeight());
        text(g, "TRACKS", {12, 0, header_width - 20, ruler_height}, p.muted, 11, true);
        for (int i = first_visible(); i < static_cast<int>(tracks.size()) && row(i) < getHeight(); ++i) {
            const auto& track = tracks[static_cast<std::size_t>(i)];
            const auto y = row(i);
            const auto lane_height = track_height(i);
            g.setColour(i % 2 == 0 ? p.well : p.alternate);
            if (lane_height == 0 || y + lane_height <= lane_top()) continue;
            g.fillRect(header_width, std::max(y, lane_top()), getWidth() - header_width, y + lane_height - std::max(y, lane_top()));
            juce::Graphics::ScopedSaveState guard(g);
            g.reduceClipRegion(0, lane_top(), getWidth(), getHeight() - lane_top());
            if (state.selection.track == track.id) {
                g.setColour(p.accent.withAlpha(0.13f));
                g.fillRect(0, y, header_width, lane_height);
            }
            const auto colour = track_colour(track.id.value);
            g.setColour(colour);
            g.fillRect(0, y, 5, lane_height - 1);
            const bool parent = has_children(track.id);
            if (lane_height > compact_height) {
                if (!parent || lane_height >= 44)
                    text(g, juce::String(i + 1).paddedLeft('0', 2), {10, y + 4, 22, 21}, p.muted, 12, true);
                if (parent) paint_folder_button(g, p, folder_button(i), folder(track.id));
            }
            const int indent = paint_ancestry(g, track.parent, y, lane_height);
            if (lane_height > compact_height)
                text(g, track.name, {35 + indent, y + std::min(4, (lane_height - 21) / 2), header_width - 177 - indent, 21}, p.ink,
                     lane_height < 28 ? 12 : 14, true);
            const auto variants = track_switch(i);
            const bool covered = variants && variants->getY() < y + 42; // The switch takes the line of the label on a low track.
            const auto label_width = header_width - 177 - indent - (track_plus(i) ? 18 : 0);
            if (lane_height >= 40 && track.input.first) {
                if (!covered) text(g, input_label(track.input) + (track.input.monitor ? "  MON" : ""), {35 + indent, y + 25, std::min(76, label_width), 17}, p.muted, 12);
                paint_input(g, track.input, {35 + indent, y + 42, 63, 5});
            } else if (lane_height >= 40 && !covered)
                text(g, !track.regions.empty() && track.clips.empty() ? juce::String("Audio") : juce::String(device_label(state.devices, track.instrument)), {35 + indent, y + 25, label_width, 17}, p.muted, 12);
            paint_track_switch(g, p, i);
            g.setColour(p.line);
            g.drawHorizontalLine(y + lane_height - 1, 0, static_cast<float>(getWidth()));
        }
        {
            // Lane headers stay while their track row is scrolled above the view.
            juce::Graphics::ScopedSaveState guard(g);
            g.reduceClipRegion(0, lane_top(), header_width, getHeight() - lane_top());
            for (int i = first_visible(); i < static_cast<int>(tracks.size()) && row(i) < getHeight(); ++i) {
                const auto& bands = bands_of(i);
                for (std::size_t band = 0; band < bands.size(); ++band)
                    paint_band_header(g, p, tracks[static_cast<std::size_t>(i)], bands[band], band_box(i, band));
            }
            const auto& buses = bus_bands();
            for (std::size_t i = 0; i < buses.size(); ++i)
                if (const auto channel = automation_channel(buses[i].channel)) paint_band_header(g, p, *channel, buses[i].target, bus_box(i));
        }
        {
            juce::Graphics::ScopedSaveState guard(g);
            g.reduceClipRegion(header_width, 0, getWidth() - header_width, getHeight());
            g.setOrigin(header_width, 0);
            draw_grid(g, p, timeline, getWidth() - header_width, getHeight(), state.meter(), snap_bars ? 0 : snap);
            if (conductor) paint_timing(g, p);
            if (marker_lane()) paint_sections(g, p);
            paint_ruler_markers(g, p);
            if (time_selection) {
                const auto a = timeline.x(time_selection->first.value), b = timeline.x(time_selection->second.value);
                g.setColour(p.accent.withAlpha(0.12f));
                g.fillRect(a, static_cast<float>(lane_top()), b - a, static_cast<float>(getHeight() - lane_top()));
                const auto colour = record_range ? p.danger : p.accent;
                g.setColour(colour.withAlpha(record_range ? 0.8f : 0.45f));
                g.fillRect(a, static_cast<float>(ruler_height - 6), b - a, 6.0f);
                g.setColour(colour);
                g.drawVerticalLine(static_cast<int>(a), 0.0f, static_cast<float>(getHeight()));
                g.drawVerticalLine(static_cast<int>(b), 0.0f, static_cast<float>(getHeight()));
            }
            if (pattern_lane()) paint_patterns(g, p);
            g.reduceClipRegion(0, lane_top(), getWidth() - header_width, getHeight() - lane_top());
            for (int i = first_visible(); i < static_cast<int>(tracks.size()) && row(i) < getHeight(); ++i) {
                const auto& track = tracks[static_cast<std::size_t>(i)];
                if (track_height(i) == 0) continue;
                for (const auto& region : track.regions) {
                    const bool moving = region_drag && region_drag->changed && state.selection.regions.contains(region.id);
                    paint_region(g, p, track, region, i, region.start, region.offset, region.frames,
                                 state.selection.regions.contains(region.id), moving ? 0.30f : 1.0f);
                }
                for (const auto& clip : track.clips) {
                    const bool dragged = drag && drag->changed && state.selection.clips.contains(clip.id);
                    const bool active = state.selection.clips.contains(clip.id);
                    paint_clip(g, p, track, clip, i, clip.start.value, clip.length.value,
                               active, dragged ? 0.30f : 1.0f);
                }
            }
            if (automation)
                for (int i = first_visible(); i < static_cast<int>(tracks.size()) && row(i) < getHeight(); ++i)
                    paint_automation(g, p, tracks[static_cast<std::size_t>(i)], i);
            paint_parts(g, p);
            for (int i = first_visible(); i < static_cast<int>(tracks.size()) && row(i) < getHeight(); ++i) {
                const auto& bands = bands_of(i);
                for (std::size_t band = 0; band < bands.size(); ++band)
                    paint_band(g, p, tracks[static_cast<std::size_t>(i)], bands[band], band_box(i, band));
            }
            const auto& buses = bus_bands();
            for (std::size_t i = 0; i < buses.size(); ++i)
                if (const auto channel = automation_channel(buses[i].channel)) paint_band(g, p, *channel, buses[i].target, bus_box(i));
            if (region_drag && region_drag->changed) {
                for (const auto& item : region_drag->items) {
                    const Track* owner{};
                    const auto* found = find_region(*state.view.project, item.id, &owner);
                    if (!found) continue;
                    const auto edit = region_edit(item, region_drag->mode, region_drag->delta);
                    paint_region(g, p, *owner, *found, item.lane + region_drag->lanes, edit.start, edit.offset, edit.frames, true, 0.83f);
                }
            }
            if (drag && drag->changed) {
                for (const auto& item : drag->items) {
                    const auto found = locate(*state.view.project, item.id);
                    if (found.clip) paint_clip(g, p, *found.track, *found.clip, item.lane + drag->lanes,
                        item.start + (drag->resize ? 0 : drag->delta),
                        item.length + (drag->resize ? drag->delta : 0), true, 0.83f);
                }
            }
        }
        if (track_drag && track_drag->target) {
            const auto& target = *track_drag->target;
            g.setColour(p.accent);
            if (target.nest) {
                const auto it = std::ranges::find(tracks, target.parent, &Track::id);
                if (it != tracks.end()) {
                    auto bounds = juce::Rectangle<int>(2, row(static_cast<int>(it - tracks.begin())), header_width - 5,
                                                         track_height(static_cast<int>(it - tracks.begin())));
                    bounds = bounds.getIntersection({0, lane_top(), header_width, getHeight() - lane_top()});
                    g.drawRoundedRectangle(bounds.reduced(2).toFloat(), 4.0f, 2.0f);
                }
            } else {
                const auto y = std::clamp(target.line, lane_top(), getHeight() - 3);
                g.fillRect(8 + target.indent, y - 1, getWidth() - 8 - target.indent, 3);
                g.fillEllipse(static_cast<float>(4 + target.indent), static_cast<float>(y - 4), 8.0f, 8.0f);
            }
        }
        if (conductor) {
            text(g, "TEMPO", {12, ruler_height, header_width - 20, timing_height}, p.muted, 11, true);
            text(g, "TIME SIGNATURE", {12, ruler_height + timing_height, header_width - 20, timing_height}, p.muted, 11, true);
        }
        if (marker_lane())
            text(g, "SECTIONS", {12, conductor_bottom(), header_width - 20, timing_height}, p.muted, 11, true);
        if (pattern_lane())
            text(g, "PATTERNS", {12, marker_bottom(), header_width - 20, pattern_height}, p.ink, 11, true);
        {
            juce::Graphics::ScopedSaveState guard(g);
            g.reduceClipRegion(header_width, 0, getWidth() - header_width, getHeight());
            if (take_start && playhead > *take_start) {
                // The take that runs. Its items appear when the files are complete.
                const auto from = header_width + timeline.x(take_start->value), to = header_width + timeline.x(take_end ? std::min(playhead, *take_end).value : playhead.value);
                juce::Graphics::ScopedSaveState lanes(g);
                g.reduceClipRegion(header_width, lane_top(), getWidth() - header_width, getHeight() - lane_top());
                for (int i = first_visible(); i < static_cast<int>(tracks.size()) && row(i) < getHeight(); ++i) {
                    if (!tracks[static_cast<std::size_t>(i)].input.armed || track_height(i) <= compact_height) continue;
                    const auto area = juce::Rectangle<float>::leftTopRightBottom(static_cast<float>(from), static_cast<float>(row(i) + 2),
                                                                                static_cast<float>(to), static_cast<float>(row(i) + track_height(i) - 3));
                    g.setColour(p.danger.withAlpha(0.35f));
                    g.fillRoundedRectangle(area, 3.0f);
                    g.setColour(p.danger);
                    g.drawRoundedRectangle(area, 3.0f, 1.0f);
                }
            }
            if (show_arrangement_playhead) draw_playhead(g, p, header_width + timeline.x(playhead.value), getHeight());
        }
        if (marquee && marquee->moved) {
            // UX-004: the rubber band is a dashed rectangle over the lanes.
            juce::Graphics::ScopedSaveState guard(g);
            g.reduceClipRegion(header_width, lane_top(), getWidth() - header_width, getHeight() - lane_top());
            const auto band = marquee_bounds().toFloat();
            g.setColour(p.focus.withAlpha(0.12f));
            g.fillRect(band);
            g.setColour(p.focus);
            const float dashes[] = {5.0f, 4.0f};
            for (const auto& edge : {juce::Line<float>(band.getTopLeft(), band.getTopRight()),
                                     juce::Line<float>(band.getTopRight(), band.getBottomRight()),
                                     juce::Line<float>(band.getBottomRight(), band.getBottomLeft()),
                                     juce::Line<float>(band.getBottomLeft(), band.getTopLeft())})
                g.drawDashedLine(edge, dashes, 2, 1.0f);
        }
        g.setColour(hasKeyboardFocus(false) ? p.focus : p.line);
        g.drawVerticalLine(header_width - 1, 0, static_cast<float>(getHeight()));
        g.drawHorizontalLine(getHeight() - 1, 0, static_cast<float>(getWidth()));
    }

    void mouseMove(const juce::MouseEvent& e) override {
        const auto old = hover;
        const auto hit = hit_clip(e.x, e.y);
        hover = hit.clip ? hit.clip->id : ClipId{};
        const auto old_switch = switch_hover;
        switch_hover = {};
        const auto old_variant = std::exchange(variant_hover, variant_switch_at(e.getPosition()));
        bool edge = false;
        if (variant_hover) hover = {};
        else if (hit.clip && state.uses(hit.clip->source) < 2)
            edge = std::abs(e.x - header_width - timeline.x(hit.clip->start.value + hit.clip->length.value)) < 7;
        if (!hit.clip && !variant_hover) {
            if (const auto region = hit_region(e.x, e.y); region.region) {
                switch_hover = {region.region->id, take_part(*region.region, e.getPosition())};
                edge = switch_hover.second == VariantSwitch::Part::none && region_mode(*region.region, e.x, e.y) != RegionMode::move;
            }
        }
        const bool on_take = switch_hover.second != VariantSwitch::Part::none;
        if (!on_take) switch_hover = {};
        const bool pointing = on_take || variant_hover;
        setMouseCursor(on_resize_band(e.x, e.y) ? juce::MouseCursor::UpDownResizeCursor
                       : edge ? juce::MouseCursor::LeftRightResizeCursor
                       : pointing ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
        if (old != hover || old_switch != switch_hover || old_variant != variant_hover) repaint();
    }

    void mouseExit(const juce::MouseEvent&) override { hover = {}; switch_hover = {}; variant_hover.reset(); repaint(); }

    void mouseDown(const juce::MouseEvent& e) override {
        cancel();
        if (!on_resize_band(e.x, e.y) && variant_mouse(e)) return;
        if (e.y >= lane_top()) chosen_place.reset();
        if (e.x < header_width && e.y >= lane_top() && e.mods.isLeftButtonDown()) {
            const auto index = lane_at(e.y);
            const auto& tracks = state.view.project->tracks;
            if (index < static_cast<int>(tracks.size())) {
                const auto& track = tracks[static_cast<std::size_t>(index)];
                // Drag the bottom edge of a header to resize the track; double-click it to restore the default.
                if (on_resize_band(e.x, e.y)) {
                    if (e.getNumberOfClicks() > 1) {
                        track_heights.erase(track.id.value);
                        layout_changed();
                    } else height_drag = HeightDrag{track.id, index, e.y, track_height(index)};
                    return;
                }
                if (track_height(index) > compact_height && has_children(track.id) && folder_button(index).contains(e.getPosition())) {
                    cycle_folder(track.id);
                    return;
                }
            }
        }
        if (e.x < header_width && e.getNumberOfClicks() > 1 && create_track) {
            const auto index = lane_at(e.y);
            const auto& items = state.view.project->tracks;
            const auto parent = e.mods.isShiftDown() && index >= 0 && index < static_cast<int>(items.size())
                ? items[static_cast<std::size_t>(index)].id : TrackId{};
            create_track(parent, e.y);
            return;
        }
        if (conductor && e.y >= ruler_height && e.y < conductor_bottom() && e.x >= header_width) {
            timing_mouse(e);
            return;
        }
        if (e.y < ruler_height && e.x >= header_width) {
            // Right-click inserts or edits tempo and time signature changes. Double-click edits a flagged change.
            if (e.mods.isPopupMenu()) ruler_menu(e);
            else if (e.getNumberOfClicks() > 1) ruler_edit(e);
            else {
                const auto tick = e.mods.isAltDown() ? clamp_tick(timeline.tick(e.x - header_width))
                                                     : snapped(timeline.tick(e.x - header_width));
                // Shift extends the time selection from the play cursor; a drag draws a new one.
                if (e.mods.isShiftDown()) {
                    const auto from = time_selection ? time_selection->first.value : playhead.value;
                    set_time_selection(from, tick);
                } else {
                    if (seek) seek({tick});
                    ruler_drag = RulerDrag{tick, false};
                }
            }
            return;
        }
        if (marker_lane() && e.y >= conductor_bottom() && e.y < marker_bottom() && e.x >= header_width) {
            section_mouse(e);
            return;
        }
        if (pattern_lane() && e.y >= marker_bottom() && e.y < lane_top()) {
            pattern_mouse(e);
            return;
        }
        if (e.y < lane_top()) return;
        // A plain click in the lanes places the play cursor there, as the ruler does. Alt ignores the snap.
        const auto place_cursor = [&] {
            if (!seek || e.x < header_width || !e.mods.isLeftButtonDown() || e.mods.isShiftDown() ||
                e.mods.isCommandDown() || e.getNumberOfClicks() > 1 || draw) return;
            const auto raw = timeline.tick(e.x - header_width);
            seek({std::max<std::int64_t>(0, e.mods.isAltDown() ? raw : snapped(raw))});
        };
        const int lane = lane_at(e.y);
        const auto& tracks = state.view.project->tracks;
        if (const auto bus = bus_at(e.y)) {
            const auto item = bus_bands()[*bus];
            const auto channel = automation_channel(item.channel);
            if (channel && e.x >= header_width) automation_mouse(e, *channel, item.target, bus_box(*bus), true);
            else if (channel && e.mods.isPopupMenu()) automation_menu(*channel, e.getPosition());
            return;
        }
        if (lane < 0 || lane >= static_cast<int>(tracks.size())) {
            // A plain click below the tracks clears the item selection, as a click on empty lane space does.
            if (e.x >= header_width && e.mods.isLeftButtonDown() && !e.mods.isShiftDown() && !e.mods.isCommandDown()) {
                state.selection.choose(state.selection.track, {}, false);
                state.publish();
            }
            place_cursor();
            begin_marquee(e);
            return;
        }
        const auto& track = tracks[static_cast<std::size_t>(lane)];
        if (const auto band = band_at(e.y); band.lane == lane) {
            if (e.x >= header_width) automation_mouse(e, track, bands_of(lane)[band.band], band_box(lane, band.band), true);
            else {
                state.selection.choose(track.id, {}, false);
                state.publish();
                if (e.mods.isPopupMenu()) automation_menu(track, e.getPosition());
            }
            return;
        }
        if (automation && e.x >= header_width) {
            automation_mouse(e, track, automation_target(track), overlay_box(lane), false);
            return;
        }
        const auto hit = hit_clip(e.x, e.y);
        state.selection.piano = false;
        if (hit.clip) {
            const bool toggle = e.mods.isShiftDown() || e.mods.isCommandDown();
            if (toggle || !state.selection.clips.contains(hit.clip->id)) {
                state.selection.choose(track.id, hit.clip->id, toggle);
            } else if (state.selection.clip != hit.clip->id) {
                state.selection.clip = hit.clip->id;
                state.selection.notes.clear();
            }
            state.publish();
            if (e.mods.isPopupMenu()) { menu(track.id, hit.clip->id, e.getPosition()); return; }
            if (e.getNumberOfClicks() > 1) {
                state.selection.piano = true;
                state.publish();
                if (pianoOpened) pianoOpened();
                return;
            }
            if (toggle) return;
            place_cursor();
            const auto edge = header_width + timeline.x(hit.clip->start.value + hit.clip->length.value);
            const bool resize = std::abs(e.x - edge) <= 7 && state.selection.clips.size() == 1;
            if (resize && state.uses(hit.clip->source) > 1) {
                if (report) report("Make this clip unique or resize the pattern in its properties.");
                return;
            }
            Drag next{state.view.revision, state.generation, e.x, lane, hit.clip->start.value, resize, {}, false, 0, 0};
            for (int index = 0; index < static_cast<int>(tracks.size()); ++index) {
                for (const auto& clip : tracks[static_cast<std::size_t>(index)].clips) {
                    if (state.selection.clips.contains(clip.id)) {
                        std::int64_t min_length = 1;
                        for (const auto& note : source_of(*state.view.project, clip).notes)
                            min_length = std::max(min_length, note.data.start.value + note.data.duration.value);
                        next.items.push_back({clip.id, index, clip.start.value, clip.length.value, min_length});
                    }
                }
            }
            drag = std::move(next);
            return;
        }
        if (const auto hit_audio = hit_region(e.x, e.y); hit_audio.region) {
            const auto id = hit_audio.region->id;
            const bool toggle = e.mods.isShiftDown() || e.mods.isCommandDown();
            if (toggle || !state.selection.regions.contains(id)) {
                state.selection.choose_region(track.id, id, toggle);
                select_group(*hit_audio.region, state.selection.regions.contains(id));
            } else state.selection.track = track.id;
            state.publish();
            if (e.mods.isPopupMenu()) { region_menu(id, e.getPosition()); return; }
            if (toggle) return;
            if (const auto part = take_part(*hit_audio.region, e.getPosition()); part != VariantSwitch::Part::none) {
                if (part == VariantSwitch::Part::name) take_menu(id);
                else perform([&] { cycle_takes(with_group(id), part == VariantSwitch::Part::previous); });
                return;
            }
            place_cursor();
            const auto mode = state.selection.regions.size() == 1 ? region_mode(*hit_audio.region, e.x, e.y) : RegionMode::move;
            RegionDrag next{state.view.revision, state.generation, e.x, lane, mode, {}, false, 0, 0};
            for (int index = 0; index < static_cast<int>(tracks.size()); ++index)
                for (const auto& region : tracks[static_cast<std::size_t>(index)].regions)
                    if (state.selection.regions.contains(region.id)) {
                        const auto* asset = find_asset(*state.view.project, region.asset);
                        next.items.push_back({region.id, index, region.start, region.offset, region.frames,
                                              asset ? asset->metadata.frames : region.offset + region.frames,
                                              asset ? asset->metadata.rate : 48000u, region.fade_in, region.fade_out,
                                              region.reversed, region.stretch,
                                              region.snap ? std::optional(region_anchor(*state.view.project, region)) : std::nullopt});
                    }
            if (!next.items.empty()) region_drag = std::move(next);
            return;
        }
        const bool additive = e.x >= header_width && (e.mods.isShiftDown() || e.mods.isCommandDown());
        if (!additive) state.selection.choose(track.id, {}, false);
        else state.selection.track = track.id;
        state.publish();
        if (e.mods.isPopupMenu()) { menu(track.id, {}, e.getPosition()); return; }
        begin_marquee(e);
        if (e.x < header_width && e.mods.isLeftButtonDown())
            track_drag = TrackDrag{state.view.revision, state.generation, track.id, {}};
        place_cursor();
        if (e.x >= header_width && (draw || e.getNumberOfClicks() > 1)) {
            const auto tick = std::min(snapped(timeline.tick(e.x - header_width)), max_tick - 1);
            const auto length = std::min(state.meter().position({tick}).meter.bar_ticks(), max_tick - tick);
            perform([&] {
                const auto ids = state.commit({AddClip{track.id, "MIDI Clip", {tick}, {length}}});
                state.selection.choose(track.id, {ids.front()}, false);
                state.publish();
            });
        }
    }

    void mouseDrag(const juce::MouseEvent& e) override {
        if (marquee) {
            drag_marquee(e.getPosition());
            return;
        }
        if (ruler_drag) {
            if (!ruler_drag->moved && e.getDistanceFromDragStartX() * e.getDistanceFromDragStartX() < 16) return;
            ruler_drag->moved = true;
            const auto tick = e.mods.isAltDown() ? clamp_tick(timeline.tick(e.x - header_width))
                                                 : snapped(timeline.tick(e.x - header_width));
            set_time_selection(ruler_drag->anchor, tick);
            return;
        }
        if (height_drag) {
            set_track_height(height_drag->id, height_drag->height + e.y - height_drag->y);
            return;
        }
        if (automation_drag) {
            automation_move(e);
            return;
        }
        if (track_drag) {
            if (track_drag->generation != state.generation || track_drag->base != state.view.revision) {
                cancel();
                return;
            }
            if (e.getDistanceFromDragStart() < 5) { track_drag->target.reset(); repaint(); return; }
            if (e.x >= 0 && e.x < header_width && e.y >= lane_top() && e.y < getHeight()) {
                const int step = e.y < lane_top() + 10 ? -1 : e.y >= getHeight() - 10 ? 1 : 0;
                if (step) {
                    beginDragAutoRepeat(55);
                    scroll_y += step * 12;
                    viewport_changed();
                }
            }
            track_drag->target = track_target(e.getPosition(), track_drag->id);
            repaint();
            return;
        }
        if (fading()) {
            auto& d = *region_drag;
            if (d.generation != state.generation || d.base != state.view.revision) { cancel(); return; }
            const auto& item = d.items.front();
            const auto& c = clock(item.rate);
            const auto origin = c.frame(item.start).value;
            const auto at = c.frame({std::max<std::int64_t>(0, timeline.tick(e.x - header_width))}).value;
            const auto inside = std::clamp<std::uint64_t>(at > origin ? at - origin : 0, 0, item.played());
            d.fade = d.mode == RegionMode::fade_in ? std::min(inside, item.played() - item.fade_out)
                                                   : std::min(item.played() - inside, item.played() - item.fade_in);
            d.changed = d.fade != (d.mode == RegionMode::fade_in ? item.fade_in : item.fade_out);
            repaint();
            return;
        }
        if (region_drag) {
            auto& d = *region_drag;
            if (d.generation != state.generation || d.base != state.view.revision) { cancel(); return; }
            const auto dx = static_cast<std::int64_t>(std::llround((e.x - d.x) / timeline.pixels_per_tick()));
            const auto& lead = d.items.front();
            const auto origin = d.mode == RegionMode::right ? region_end_tick(lead.start, lead.played(), lead.rate).value
                                                             : d.mode == RegionMode::move && lead.anchor ? lead.anchor->value : lead.start.value;
            d.delta = (snap > 0 || snap_bars) && !e.mods.isAltDown() ? snapped(origin + dx) - origin : dx;
            const auto size = static_cast<int>(state.view.project->tracks.size());
            d.lanes = d.mode == RegionMode::move ? lane_at(e.y) - d.lane : 0;
            for (const auto& item : d.items) {
                d.delta = clamp_region_delta(item, d.mode, d.delta);
                d.lanes = std::clamp(d.lanes, -item.lane, size - item.lane - 1);
            }
            d.changed = d.delta != 0 || d.lanes != 0;
            repaint();
            return;
        }
        if (marker_drag) {
            section_drag(e);
            return;
        }
        if (pattern_drag) {
            auto& current = *pattern_drag;
            if (current.generation != state.generation || current.base != state.view.revision) { cancel(); return; }
            const auto delta = std::llround((e.x - current.x) / timeline.pixels_per_tick());
            current.target.value = std::clamp(snapped(current.start.value + delta), std::int64_t{},
                                              max_tick - current.length.value);
            repaint();
            return;
        }
        if (!drag || drag->generation != state.generation) return;
        auto& d = *drag;
        const auto dx = static_cast<std::int64_t>(std::llround((e.x - d.x) / timeline.pixels_per_tick()));
        if (snap > 0 || snap_bars) {
            const auto origin = d.resize ? d.items.front().start + d.items.front().length : d.anchor;
            d.delta = snapped(origin + dx) - origin;
        } else d.delta = dx;
        const auto size = static_cast<int>(state.view.project->tracks.size());
        d.lanes = d.resize ? 0 : lane_at(e.y) - d.lane;
        for (const auto& item : d.items) {
            d.delta = d.resize ? std::clamp(d.delta, item.min_length - item.length, max_tick - item.start - item.length)
                : std::clamp(d.delta, -item.start, max_tick - item.start - item.length);
            d.lanes = std::clamp(d.lanes, -item.lane, size - item.lane - 1);
        }
        d.changed = d.delta != 0 || d.lanes != 0;
        repaint();
    }

    void mouseUp(const juce::MouseEvent& e) override {
        if (marquee) {
            marquee.reset();
            repaint();
            return;
        }
        if (ruler_drag) {
            // A click without a drag clears the time selection.
            if (!ruler_drag->moved) clear_time_selection();
            ruler_drag.reset();
            return;
        }
        if (height_drag) {
            height_drag.reset();
            return;
        }
        if (automation_drag) {
            automation_release();
            return;
        }
        if (track_drag) {
            const auto current = *track_drag;
            cancel();
            if (current.target && current.generation == state.generation && current.base == state.view.revision &&
                current.target == track_target(e.getPosition(), current.id)) {
                perform([&] {
                    const auto& target = *current.target;
                    const Command command = target.nest ? Command{SetTrackParent{current.id, target.parent}}
                                                        : Command{MoveTrack{current.id, target.parent, target.position}};
                    state.commit(std::span(&command, 1), current.base);
                    reveal(current.id);
                });
            }
            return;
        }
        if (fading()) {
            auto d = std::move(*region_drag);
            cancel();
            if (!d.changed || d.generation != state.generation) return;
            const auto& item = d.items.front();
            perform([&] {
                const Command command = d.mode == RegionMode::fade_in ? SetRegionFades{item.id, d.fade, item.fade_out}
                                                                      : SetRegionFades{item.id, item.fade_in, d.fade};
                state.commit(std::span(&command, 1), d.base);
            });
            return;
        }
        if (region_drag) {
            auto d = std::move(*region_drag);
            cancel();
            if (!d.changed || d.generation != state.generation) return;
            perform([&] {
                std::vector<Command> commands;
                for (const auto& item : d.items) {
                    const auto edit = region_edit(item, d.mode, d.delta);
                    if (d.mode == RegionMode::move) {
                        const auto track = state.view.project->tracks.at(static_cast<std::size_t>(item.lane + d.lanes)).id;
                        if (item.anchor) commands.emplace_back(AlignAudioRegion{item.id, track, {item.anchor->value + d.delta}});
                        else commands.emplace_back(MoveAudioRegion{item.id, track, edit.start});
                    }
                    else commands.emplace_back(TrimAudioRegion{item.id, edit.start, edit.offset, edit.frames});
                }
                state.commit(commands, d.base);
            });
            return;
        }
        if (marker_drag) {
            section_release();
            return;
        }
        if (pattern_drag) {
            const auto current = *pattern_drag;
            cancel();
            if (current.target != current.start && current.generation == state.generation)
                perform([&] {
                    const std::array<Command, 1> commands{MovePatternPlacement{current.id, current.target}};
                    state.commit(commands, current.base);
                });
            return;
        }
        if (!drag) return;
        auto d = std::move(*drag);
        cancel();
        if (!d.changed || d.generation != state.generation) return;
        perform([&] {
            std::vector<Command> commands;
            for (const auto& item : d.items) {
                if (d.resize) commands.emplace_back(ResizeClip{item.id, {item.length + d.delta}});
                else commands.emplace_back(MoveClip{item.id, state.view.project->tracks.at(
                    static_cast<std::size_t>(item.lane + d.lanes)).id, {item.start + d.delta}});
            }
            state.commit(commands, d.base);
        });
    }

    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override {
        if (e.mods.isCommandDown() || e.mods.isCtrlDown()) return zoom_at_cursor(wheel_zoom(wheel));
        if (e.mods.isShiftDown() || wheel.deltaX != 0.0f) timeline.scroll(-300.0 * (wheel.deltaX != 0.0f ? wheel.deltaX : wheel.deltaY));
        else scroll_y -= static_cast<int>(wheel.deltaY * 180);
        viewport_changed();
    }

    bool keyPressed(const juce::KeyPress& key) override {
        if (key == juce::KeyPress::escapeKey) return cancel();
        if (key == juce::KeyPress::returnKey && state.selection.pattern_placement.value != 0 && rackOpened) {
            rackOpened();
            return true;
        }
        if (conductor && key.getModifiers().isAltDown() && seek) {
            if (key.getKeyCode() == juce::KeyPress::leftKey) { seek(state.meter().previous_bar(playhead)); return true; }
            if (key.getKeyCode() == juce::KeyPress::rightKey) { seek(state.meter().next_bar(playhead)); return true; }
        }
        return false;
    }

    juce::String automation_label(const AutomationChannel&, const AutomationTarget&) const;
    juce::String automation_text(const AutomationChannel&, const AutomationTarget&, int value) const;

private:
    WorkspaceState& state;
    Theme& theme;
    struct ArmButton final : LampButton {
        explicit ArmButton(Theme& appearance) : LampButton(appearance, "R", {}) { onClick = [this] { if (pressed) pressed(false); }; }
        void mouseDown(const juce::MouseEvent& event) override {
            if (event.mods.isPopupMenu()) { if (pressed) pressed(true); }
            else LampButton::mouseDown(event);
        }
        void mouseUp(const juce::MouseEvent& event) override { if (!event.mods.isPopupMenu()) LampButton::mouseUp(event); }
        std::function<void(bool list)> pressed;
    };
    struct Switches {
        explicit Switches(Theme& appearance) : arm(appearance), fx(appearance), power(appearance) {}
        TrackId id{};
        Revision base{};
        ArmButton arm;
        juce::TextButton mute{"M"}, solo{"S"};
        ChainButton fx;
        ChainPower power;
    };
    // The level of the inputs of a track, one row of LEDs each.
    void paint_input(juce::Graphics& g, const TrackInput& input, juce::Rectangle<int> area) const {
        constexpr int count = 9;
        const auto& p = theme.colors;
        const auto height = (area.getHeight() - static_cast<int>(input.channels) + 1) / static_cast<int>(input.channels);
        for (unsigned side = 0; side < input.channels; ++side) {
            const auto level = input_level ? input_level(input.first + side) : 0.0f;
            const auto decibels = 20.0f * std::log10(std::max(level, 1e-6f));
            for (int i = 0; i < count; ++i) {
                // 6 dB each, from -48 dBFS. The last one is a clipped input.
                const auto from = i + 1 == count ? -0.1f : -48.0f + 6.0f * static_cast<float>(i);
                g.setColour(decibels >= from ? i + 1 == count ? p.danger : i + 2 == count ? p.focus : p.meter : p.grid);
                g.fillRect(area.getX() + i * 7, area.getY() + static_cast<int>(side) * (height + 1), 6, height);
            }
        }
    }
    std::vector<std::unique_ptr<Switches>> switches;
    int scroll_y{};
    ClipId hover;
    std::pair<AudioRegionId, VariantSwitch::Part> switch_hover{}; // The take switch under the mouse.
    std::uint64_t layout_version{};
    struct BusBand { std::uint64_t channel; AutomationTarget target; };
    struct Layout {
        const Project* project{};
        Revision revision{};
        std::uint64_t generation{};
        int default_height{};
        std::uint64_t version{};
        std::vector<int> heights;
        std::vector<int> offsets;
        std::vector<std::vector<AutomationTarget>> bands;
        std::vector<BusBand> buses;
    };
    mutable Layout layout;
    struct HeightDrag { TrackId id; int lane, y, height; };
    struct RulerDrag { std::int64_t anchor; bool moved; };
    std::optional<RulerDrag> ruler_drag;
    void set_time_selection(std::int64_t a, std::int64_t b) {
        chosen_place.reset();
        if (a == b) time_selection.reset();
        else time_selection = std::pair{Tick{std::min(a, b)}, Tick{std::max(a, b)}};
        repaint();
    }
    std::optional<HeightDrag> height_drag;
    // Folder button of a parent track header, and the resize band along the bottom of every header.
    juce::Rectangle<int> folder_button(int index) const {
        const auto y = row(index), h = track_height(index);
        return h >= 44 ? juce::Rectangle<int>{10, y + 25, 20, 16} : juce::Rectangle<int>{10, y + (h - 16) / 2, 20, 16};
    }
    bool on_resize_band(int x, int y) const {
        if (x >= header_width || y < lane_top()) return false;
        const auto index = lane_at(y);
        if (index >= static_cast<int>(state.view.project->tracks.size()) || track_height(index) <= compact_height) return false;
        return row(index) + track_height(index) - y <= 4;
    }

    struct Item { ClipId id; int lane; std::int64_t start, length, min_length; };
    struct Drag {
        Revision base;
        std::uint64_t generation;
        int x, lane;
        std::int64_t anchor;
        bool resize;
        std::vector<Item> items;
        bool changed;
        std::int64_t delta;
        int lanes;
    };
    static void paint_folder_button(juce::Graphics& g, const Palette& p, juce::Rectangle<int> area, Folder state) {
        const auto box = area.toFloat().reduced(2.0f);
        g.setColour(p.muted);
        g.drawRoundedRectangle(box, 2.0f, 1.0f);
        const auto c = box.getCentre();
        juce::Path arrow;
        if (state == Folder::collapsed) arrow.addTriangle(c.x - 2.5f, c.y - 4.0f, c.x - 2.5f, c.y + 4.0f, c.x + 3.0f, c.y);
        else arrow.addTriangle(c.x - 4.0f, c.y - 2.5f, c.x + 4.0f, c.y - 2.5f, c.x, c.y + 3.0f);
        g.setColour(state == Folder::open ? p.ink : p.accent);
        g.fillPath(arrow);
        if (state == Folder::compact) g.fillRect(box.getX() + 3.0f, box.getBottom() - 3.0f, box.getWidth() - 6.0f, 1.0f);
    }
    // The validated hierarchy is bounded. Draw root first so each guide stays in its column.
    int paint_ancestry(juce::Graphics& g, TrackId parent, int y, int lane_height) const {
        if (!parent.value) return 0;
        const auto& tracks = state.view.project->tracks;
        const auto ancestor = std::ranges::find(tracks, parent, &Track::id);
        if (ancestor == tracks.end()) return 0;
        const auto offset = paint_ancestry(g, ancestor->parent, y, lane_height);
        g.setColour(track_colour(parent.value));
        g.fillRect(33 + offset, y, 2, lane_height - 1);
        return offset + 8;
    }

    // Dropping on the middle of a header nests the track. Near a header edge it reorders.
    struct TrackDrop {
        bool nest{};
        TrackId parent{};
        std::size_t position{};
        int line{}, indent{};
        bool operator==(const TrackDrop&) const = default;
    };
    struct TrackDrag {
        Revision base;
        std::uint64_t generation;
        TrackId id;
        std::optional<TrackDrop> target;
    };
    std::optional<TrackDrag> track_drag;
    int depth(TrackId id) const {
        const auto& tracks = state.view.project->tracks;
        int levels = 0;
        for (auto it = std::ranges::find(tracks, id, &Track::id); it != tracks.end() && it->parent.value; ++levels)
            it = std::ranges::find(tracks, it->parent, &Track::id);
        return levels;
    }
    bool inside(TrackId candidate, TrackId root) const {
        const auto& tracks = state.view.project->tracks;
        for (auto id = candidate; id.value;) {
            if (id == root) return true;
            const auto it = std::ranges::find(tracks, id, &Track::id);
            if (it == tracks.end()) return false;
            id = it->parent;
        }
        return false;
    }
    std::optional<TrackDrop> track_target(juce::Point<int> point, TrackId source) const {
        if (!getLocalBounds().contains(point) || point.x >= header_width || point.y < lane_top()) return {};
        const auto& tracks = state.view.project->tracks;
        const auto from = std::ranges::find(tracks, source, &Track::id);
        if (from == tracks.end()) return {};
        // Sibling positions exclude the dragged track, which the move detaches first.
        const auto siblings_before = [&](TrackId parent, std::size_t end) {
            std::size_t count = 0;
            for (std::size_t i = 0; i < end && i < tracks.size(); ++i)
                if (tracks[i].parent == parent && tracks[i].id != source) ++count;
            return count;
        };
        const auto index = static_cast<std::size_t>(lane_at(point.y));
        if (index >= tracks.size())
            return TrackDrop{false, {}, siblings_before({}, tracks.size()), row(static_cast<int>(tracks.size())), 0};
        const auto& target = tracks[index];
        if (inside(target.id, source)) return {};
        const auto within = point.y - row(static_cast<int>(index));
        const auto lane_height = track_height(static_cast<int>(index));
        const auto edge = std::max(6, lane_height / 4);
        if (within >= edge && within < lane_height - edge) {
            if (from->parent == target.id) return {};
            return TrackDrop{true, target.id, 0, 0, 0};
        }
        if (within < edge)
            return TrackDrop{false, target.parent, siblings_before(target.parent, index), row(static_cast<int>(index)), 8 * depth(target.id)};
        auto end = index + 1;
        while (end < tracks.size() && inside(tracks[end].id, target.id)) ++end;
        // Under an expanded folder header the track becomes its first child.
        if (end > index + 1)
            return TrackDrop{false, target.id, 0, row(static_cast<int>(index) + 1), 8 * (depth(target.id) + 1)};
        return TrackDrop{false, target.parent, siblings_before(target.parent, end), row(static_cast<int>(end)), 8 * depth(target.id)};
    }
    std::optional<Drag> drag;

    // UX-004: a drag on empty lane space selects every clip and audio item the dashed rectangle touches.
    // Shift or Ctrl adds to the selection held when the drag began. Selection is workspace-local state.
    struct Marquee {
        juce::Point<int> anchor, current;
        std::set<ClipId> clips;
        std::set<AudioRegionId> regions;
        bool moved{};
    };
    std::optional<Marquee> marquee;

    void begin_marquee(const juce::MouseEvent& e) {
        if (e.x < header_width || !e.mods.isLeftButtonDown() || e.mods.isPopupMenu() || e.getNumberOfClicks() > 1 || draw)
            return;
        const bool additive = e.mods.isShiftDown() || e.mods.isCommandDown();
        marquee = Marquee{e.getPosition(), e.getPosition(),
                          additive ? state.selection.clips : std::set<ClipId>{},
                          additive ? state.selection.regions : std::set<AudioRegionId>{}, false};
    }
    juce::Rectangle<int> marquee_bounds() const {
        return marquee ? juce::Rectangle<int>(marquee->anchor, marquee->current) : juce::Rectangle<int>{};
    }
    void drag_marquee(juce::Point<int> position) {
        auto& band = *marquee;
        band.current = {std::clamp(position.x, header_width, getWidth()), std::clamp(position.y, lane_top(), getHeight())};
        if (!band.moved && band.anchor.getDistanceSquaredFrom(band.current) < 16) return;
        band.moved = true;
        const auto area = marquee_bounds();
        const auto low = timeline.tick(std::max(0, area.getX() - header_width));
        const auto high = timeline.tick(std::max(0, area.getRight() - header_width));
        auto& selection = state.selection;
        selection.clips = band.clips;
        selection.regions = band.regions;
        selection.notes.clear();
        const auto& tracks = state.view.project->tracks;
        TrackId first{};
        for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
            const auto top = row(i), height = track_height(i);
            if (height == 0 || top + height <= area.getY() || top >= area.getBottom()) continue;
            const auto& track = tracks[static_cast<std::size_t>(i)];
            bool touched = false;
            for (const auto& clip : track.clips)
                if (clip.start.value <= high && clip.start.value + clip.length.value >= low) {
                    selection.clips.insert(clip.id);
                    touched = true;
                }
            for (const auto& region : track.regions) {
                const auto* asset = find_asset(*state.view.project, region.asset);
                const auto end = asset ? region_end_tick(region.start, played_frames(region), asset->metadata.rate).value : region.start.value;
                if (region.start.value <= high && end >= low) {
                    selection.regions.insert(region.id);
                    touched = true;
                }
            }
            if (touched && !first.value) first = track.id;
        }
        if (first.value) selection.track = first;
        selection.clip = selection.clips.empty() ? ClipId{} : *selection.clips.begin();
        state.publish();
        repaint();
    }

    // AUDIO-002: shade outside the equal-power fade curves and mark the fade handles.
    void paint_fades(juce::Graphics& g, const Palette& p, const AudioRegion& region, Tick start, std::uint64_t frames,
                     unsigned rate, juce::Rectangle<float> box, float opacity) const {
        auto fade_in = std::min(region.fade_in, frames), fade_out = std::min(region.fade_out, frames - fade_in);
        if (fading() && region_drag->items.front().id == region.id) {
            if (region_drag->mode == RegionMode::fade_in) fade_in = region_drag->fade;
            else fade_out = region_drag->fade;
        }
        const auto& c = clock(rate);
        const auto origin = c.frame(start).value;
        const auto x_at = [&](std::uint64_t offset) { return timeline.x(c.tick({origin + offset}).value); };
        const auto curve = [&](std::uint64_t from, std::uint64_t length, bool rising) {
            if (length == 0) return;
            juce::Path shade, line;
            const auto a = x_at(from), b = x_at(from + length);
            const int steps = std::clamp(static_cast<int>(b - a) / 3, 4, 64);
            shade.startNewSubPath(a, box.getY());
            for (int i = 0; i <= steps; ++i) {
                const auto t = static_cast<float>(i) / static_cast<float>(steps);
                const auto gain = std::sin(std::numbers::pi_v<float> * 0.5f * (rising ? t : 1 - t));
                const auto point = juce::Point<float>{a + (b - a) * t, box.getBottom() - gain * box.getHeight()};
                shade.lineTo(point);
                if (i == 0) line.startNewSubPath(point);
                else line.lineTo(point);
            }
            shade.lineTo(b, box.getY());
            shade.closeSubPath();
            g.setColour(p.well.withAlpha(0.55f * opacity));
            g.fillPath(shade);
            g.setColour(p.ink.withAlpha(0.7f * opacity));
            g.strokePath(line, juce::PathStrokeType(1.2f));
        };
        curve(0, fade_in, true);
        curve(frames - fade_out, fade_out, false);
        if (box.getHeight() < 30) return;
        g.setColour(p.ink.withAlpha(0.8f * opacity));
        for (const auto x : {x_at(fade_in), x_at(frames - fade_out)})
            g.fillRect(juce::Rectangle<float>{x - 3, box.getY() + 1, 6, 6});
    }
    // ADR-097: the point of the item that lands on the grid.
    void paint_snap_point(juce::Graphics& g, const Palette& p, const AudioRegion& region, Tick start, std::uint64_t offset,
                          std::uint64_t frames, unsigned rate, juce::Rectangle<float> box, float opacity) const {
        if (!region.snap) return;
        // An edge drag moves the start, and the accent stays where it sounds.
        const auto cut = region.reversed ? static_cast<std::int64_t>(region.offset + region.frames) - static_cast<std::int64_t>(offset + frames)
                                         : static_cast<std::int64_t>(offset) - static_cast<std::int64_t>(region.offset);
        const auto left = static_cast<std::int64_t>(region.snap) - cut;
        if (left < 0 || left >= static_cast<std::int64_t>(frames)) return;
        const auto& c = clock(rate);
        const auto x = timeline.x(c.tick({c.frame(start).value + played_frames(static_cast<std::uint64_t>(left), region.stretch)}).value);
        g.setColour(p.focus.withAlpha(opacity));
        g.fillRect(juce::Rectangle<float>{x - 0.75f, box.getY(), 1.5f, box.getHeight()});
        juce::Path flag;
        flag.addTriangle(x, box.getBottom() - 8, x + 7, box.getBottom(), x - 7, box.getBottom());
        g.fillPath(flag);
    }
    enum class RegionMode { move, left, right, fade_in, fade_out };
    struct RegionItem {
        AudioRegionId id;
        int lane;
        Tick start;
        std::uint64_t offset, frames, asset_frames;
        unsigned rate;
        std::uint64_t fade_in{}, fade_out{};
        bool reversed{};
        std::uint32_t stretch{unit_stretch};
        std::optional<Tick> anchor{}; // Where the snap point sounds, when the item has one (ADR-097).
        std::uint64_t played() const { return played_frames(frames, stretch); }
        // Source frames that an edge drag can reveal before the timeline start and after the timeline end.
        std::uint64_t room_before() const { return reversed ? asset_frames - offset - frames : offset; }
        std::uint64_t room_after() const { return reversed ? offset : asset_frames - offset - frames; }
    };
    struct RegionDrag {
        Revision base;
        std::uint64_t generation;
        int x, lane;
        RegionMode mode;
        std::vector<RegionItem> items;
        bool changed;
        std::int64_t delta;
        int lanes;
        std::uint64_t fade{}; // Fade length being dragged, in asset frames.
    };
    std::optional<RegionDrag> region_drag;
    bool fading() const {
        return region_drag && (region_drag->mode == RegionMode::fade_in || region_drag->mode == RegionMode::fade_out);
    }
    struct RegionEdit { Tick start; std::uint64_t offset, frames; };

    mutable std::map<unsigned, TempoIndex> clocks;
    mutable std::vector<TempoPoint> clock_tempos;
    const TempoIndex& clock(unsigned rate) const {
        if (clock_tempos != state.view.project->tempos) {
            clocks.clear();
            clock_tempos = state.view.project->tempos;
        }
        auto found = clocks.find(rate);
        if (found == clocks.end()) found = clocks.emplace(rate, TempoIndex(state.view.project->tempos, rate)).first;
        return found->second;
    }
    Tick region_end_tick(Tick start, std::uint64_t frames, unsigned rate) const {
        const auto& c = clock(rate);
        const auto end = c.frame(start).value + frames;
        auto tick = c.tick({end});
        if (c.frame(tick).value < end && tick.value < max_tick) ++tick.value;
        return tick;
    }
    // Frame at a fractional project tick, interpolated inside the tick for sample-level zoom.
    static double frame_at(const TempoIndex& c, double tick) {
        const auto bounded = std::clamp(tick, 0.0, static_cast<double>(max_tick - 1));
        const auto whole = static_cast<std::int64_t>(std::floor(bounded));
        const auto a = static_cast<double>(c.frame({whole}).value);
        const auto b = static_cast<double>(c.frame({whole + 1}).value);
        return a + (b - a) * (bounded - static_cast<double>(whole));
    }
    RegionEdit region_edit(const RegionItem& item, RegionMode mode, std::int64_t delta) const {
        if (mode == RegionMode::fade_in || mode == RegionMode::fade_out) return {item.start, item.offset, item.frames};
        if (mode == RegionMode::move) return {{item.start.value + delta}, item.offset, item.frames};
        const auto& c = clock(item.rate);
        const auto origin = c.frame(item.start).value;
        if (mode == RegionMode::right) {
            const auto end = region_end_tick(item.start, item.played(), item.rate).value + delta;
            const auto played = c.frame({std::max(end, item.start.value)}).value - origin;
            const auto frames = std::clamp<std::uint64_t>(source_frames(played, item.stretch), 1, item.frames + item.room_after());
            // A reversed item grows at its end by revealing earlier source frames.
            return {item.start, item.reversed ? item.offset + item.frames - frames : item.offset, frames};
        }
        const Tick start{item.start.value + delta};
        const auto moved = static_cast<std::int64_t>(c.frame(start).value) - static_cast<std::int64_t>(origin);
        const auto distance = static_cast<std::int64_t>(source_frames(static_cast<std::uint64_t>(std::abs(moved)), item.stretch));
        const auto shift = std::clamp<std::int64_t>(moved < 0 ? -distance : distance, -static_cast<std::int64_t>(item.room_before()),
                                                    static_cast<std::int64_t>(item.frames) - 1);
        const auto frames = static_cast<std::uint64_t>(static_cast<std::int64_t>(item.frames) - shift);
        return {start, item.reversed ? item.offset : static_cast<std::uint64_t>(static_cast<std::int64_t>(item.offset) + shift), frames};
    }
    std::int64_t clamp_region_delta(const RegionItem& item, RegionMode mode, std::int64_t delta) const {
        if (mode == RegionMode::move) return std::clamp(delta, -item.start.value, max_tick - 1 - item.start.value);
        const auto& c = clock(item.rate);
        if (mode == RegionMode::right) {
            const auto end = region_end_tick(item.start, item.played(), item.rate).value;
            const auto longest = region_end_tick(item.start, played_frames(item.frames + item.room_after(), item.stretch), item.rate).value;
            return std::clamp(delta, std::min<std::int64_t>(0, item.start.value + 1 - end), std::max<std::int64_t>(0, longest - end));
        }
        // The left edge can reveal earlier material down to the asset start and stops before the end.
        const auto origin = static_cast<std::int64_t>(c.frame(item.start).value);
        const auto earliest = c.tick({static_cast<std::uint64_t>(std::max<std::int64_t>(0, origin - static_cast<std::int64_t>(item.room_before() ? played_frames(item.room_before(), item.stretch) : 0)))});
        const auto latest = region_end_tick(item.start, item.played(), item.rate).value - 1;
        const auto low = std::min<std::int64_t>(0, std::max(-item.start.value, earliest.value - item.start.value));
        return std::clamp(delta, low, std::max<std::int64_t>(0, latest - item.start.value));
    }
    struct RegionHit { const Track* track{}; const AudioRegion* region{}; };
    RegionHit hit_region(int x, int y) const {
        if (x < header_width || y < lane_top()) return {};
        const auto& tracks = state.view.project->tracks;
        const auto index = lane_at(y);
        if (index >= static_cast<int>(tracks.size())) return {};
        if (y >= band_top(index)) return {};
        const auto& track = tracks[static_cast<std::size_t>(index)];
        for (auto it = track.regions.rbegin(); it != track.regions.rend(); ++it) {
            const auto* asset = find_asset(*state.view.project, it->asset);
            const auto left = static_cast<float>(header_width) + timeline.x(it->start.value);
            const auto end = asset ? region_end_tick(it->start, played_frames(*it), asset->metadata.rate).value : it->start.value;
            const auto right = std::max(left + 3, static_cast<float>(header_width) + timeline.x(end));
            if (static_cast<float>(x) >= left && static_cast<float>(x) <= right) return {&track, &*it};
        }
        return {};
    }
    VariantSwitch::Part take_part(const AudioRegion& region, juce::Point<int> at) const {
        const auto area = take_switch(region, lane_at(at.y));
        return area ? VariantSwitch::part_at(*area, at) : VariantSwitch::Part::none;
    }
    // Pixel position of a frame offset inside a region, measured in the region's asset frames.
    float region_x(const AudioRegion& region, std::uint64_t frames, unsigned rate) const {
        const auto& c = clock(rate);
        return static_cast<float>(header_width) + timeline.x(c.tick({c.frame(region.start).value + frames}).value);
    }
    RegionMode region_mode(const AudioRegion& region, int x, int y) const {
        const auto* asset = find_asset(*state.view.project, region.asset);
        if (!asset) return RegionMode::move;
        const auto left = static_cast<float>(header_width) + timeline.x(region.start.value);
        const auto right = static_cast<float>(header_width) +
            timeline.x(region_end_tick(region.start, played_frames(region), asset->metadata.rate).value);
        if (right - left < 24) return RegionMode::move;
        // AUDIO-002 fade handles sit in the region header at the end of each fade.
        if (track_height(lane_at(y)) >= header_lane && y - row(lane_at(y)) <= 18) {
            const auto rate = asset->metadata.rate;
            const auto in = region_x(region, region.fade_in, rate);
            const auto out = region_x(region, played_frames(region) - region.fade_out, rate);
            if (std::abs(static_cast<float>(x) - in) < 7) return RegionMode::fade_in;
            if (std::abs(static_cast<float>(x) - out) < 7) return RegionMode::fade_out;
        }
        if (static_cast<float>(x) - left < 7) return RegionMode::left;
        if (right - static_cast<float>(x) < 7) return RegionMode::right;
        return RegionMode::move;
    }
    // The source frames that play before a tick inside the item.
    std::optional<std::uint64_t> played_offset(const AudioRegion& item, Tick tick) const {
        const auto* asset = find_asset(*state.view.project, item.asset);
        if (!asset || tick < item.start) return {};
        const auto& c = clock(asset->metadata.rate);
        const auto frames = source_frames(c.frame(tick).value - c.frame(item.start).value, item.stretch);
        return frames < item.frames ? std::optional(frames) : std::nullopt;
    }
    static double wheel_zoom(const juce::MouseWheelDetails& wheel) {
        // One notch is about 0.2 on Windows: a 1.5x step. Bound smooth-scroll bursts.
        return std::pow(2.0, std::clamp(static_cast<double>(wheel.deltaY) * 3.0, -2.0, 2.0));
    }

    struct PatternDrag {
        Revision base;
        std::uint64_t generation;
        PatternPlacementId id;
        Tick start, length, target;
        int x;
    };
    std::optional<PatternDrag> pattern_drag;

    struct MarkerDrag {
        Revision base;
        std::uint64_t generation;
        MarkerId id;
        Tick from, span, start, length; // Original and current range.
        int x;
        bool resize;
    };
    std::optional<MarkerDrag> marker_drag;

    static constexpr int timing_height = 22;
    static constexpr int pattern_height = 34;
    bool pattern_lane() const { return show_pattern_lane || !state.view.project->pattern_placements.empty(); }
    int conductor_bottom() const { return ruler_height + (conductor ? 2 * timing_height : 0); }
    // The lane appears with the first marker.
    bool marker_lane() const { return !state.view.project->markers.empty(); }
    int marker_bottom() const { return conductor_bottom() + (marker_lane() ? timing_height : 0); }
    int lane_top() const { return marker_bottom() + (pattern_lane() ? pattern_height : 0); }
    // Row offsets from the per-track heights, rebuilt when the project or the layout changes.
    const std::vector<int>& offsets() const {
        const auto& project = state.view.project;
        if (layout.project != project.get() || layout.revision != state.view.revision || layout.generation != state.generation ||
            layout.default_height != lane_height || layout.version != layout_version) {
            const auto& tracks = project->tracks;
            layout = {project.get(), state.view.revision, state.generation, lane_height, layout_version, {}, {0}};
            // Tracks are stored in preorder, so a parent's folder state is known before its children.
            std::map<std::uint64_t, Folder> imposed;
            layout.heights.reserve(tracks.size());
            layout.bands.reserve(tracks.size());
            for (const auto& track : tracks) {
                auto inherited = Folder::open;
                if (const auto found = imposed.find(track.parent.value); track.parent.value && found != imposed.end())
                    inherited = found->second;
                const auto own = folders.find(track.id.value);
                imposed[track.id.value] = std::max(inherited, own == folders.end() ? Folder::open : own->second);
                const auto custom = track_heights.find(track.id.value);
                const auto size = inherited == Folder::collapsed ? 0 : inherited == Folder::compact ? compact_height
                                : custom == track_heights.end() ? lane_height : custom->second;
                auto& bands = layout.bands.emplace_back();
                if (automation_lanes && size > compact_height) bands = automation_bands(track);
                layout.heights.push_back(size);
                layout.offsets.push_back(layout.offsets.back() + size + static_cast<int>(bands.size()) * band_height);
            }
            // Groups and the master have no row of their own, so their volume lane always shows with the automation.
            if (automation || automation_lanes) {
                const auto add = [&](const AutomationChannel& channel) {
                    auto bands = automation_bands(channel);
                    if (const AutomationTarget volume; std::ranges::find(bands, volume) == bands.end()) bands.insert(bands.begin(), volume);
                    for (auto& target : bands) layout.buses.push_back({channel.id, std::move(target)});
                };
                for (const auto& group : project->groups) add(AutomationChannel(group));
                add(AutomationChannel(*project));
            }
        }
        return layout.offsets;
    }
    int row(int index) const {
        const auto& o = offsets();
        return lane_top() + o[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(o.size()) - 1))] - scroll_y;
    }
    int first_visible() const {
        const auto& o = offsets();
        const auto at = std::upper_bound(o.begin(), o.end() - 1, scroll_y) - o.begin() - 1;
        return std::max(0, static_cast<int>(at));
    }
    // Index of the visible track under y, or the track count below the last row. Hidden rows have no height.
    int lane_at(int y) const {
        const auto& o = offsets();
        const auto position = std::max(y, lane_top()) - lane_top() + scroll_y;
        if (position >= o.back()) return static_cast<int>(o.size()) - 1;
        return std::max(0, static_cast<int>(std::upper_bound(o.begin(), o.end() - 1, position) - o.begin()) - 1);
    }
    // Automation lanes shown below a track, and the band that contains a y position.
    const std::vector<AutomationTarget>& bands_of(int index) const {
        static const std::vector<AutomationTarget> none;
        offsets();
        return index < 0 || index >= static_cast<int>(layout.bands.size()) ? none : layout.bands[static_cast<std::size_t>(index)];
    }
    int band_top(int index) const { return row(index) + track_height(index); }
    struct BandHit { int lane{-1}; std::size_t band{}; };
    BandHit band_at(int y) const {
        if (y < lane_top()) return {};
        const auto lane = lane_at(y);
        const auto& bands = bands_of(lane);
        const auto top = band_top(lane);
        if (bands.empty() || y < top || y >= top + static_cast<int>(bands.size()) * band_height) return {};
        return {lane, static_cast<std::size_t>((y - top) / band_height)};
    }
    struct EnvelopeBox { int top, height; };
    EnvelopeBox overlay_box(int lane) const { return {row(lane), track_height(lane)}; }
    EnvelopeBox band_box(int lane, std::size_t band) const {
        return {band_top(lane) + static_cast<int>(band) * band_height, band_height};
    }
    // Lanes with points, then the one chosen from the menu.
    std::vector<AutomationTarget> automation_bands(const AutomationChannel& channel) const {
        std::vector<AutomationTarget> bands;
        for (const auto& lane : channel.automation)
            if (!lane.points.empty()) bands.push_back({lane.slot, lane.parameter});
        if (const auto chosen = automation_target(channel); std::ranges::find(bands, chosen) == bands.end())
            if (automation_targets.contains(channel.id)) bands.push_back(chosen);
        return bands;
    }
    const std::vector<BusBand>& bus_bands() const {
        offsets();
        return layout.buses;
    }
    EnvelopeBox bus_box(std::size_t index) const {
        return {row(static_cast<int>(state.view.project->tracks.size())) + static_cast<int>(index) * band_height, band_height};
    }
    std::optional<std::size_t> bus_at(int y) const {
        const auto count = bus_bands().size();
        const auto top = bus_box(0).top;
        if (y < std::max(top, lane_top()) || y >= top + static_cast<int>(count) * band_height) return {};
        return static_cast<std::size_t>((y - top) / band_height);
    }
    void clamp_scroll() {
        scroll_y = std::clamp(scroll_y, 0, std::max(0, offsets().back() + static_cast<int>(bus_bands().size()) * band_height - getHeight() + lane_top() + lane_height));
    }
    static std::int64_t clamp_tick(std::int64_t tick) { return std::clamp(tick, std::int64_t{}, max_tick); }

    ClipView hit_clip(int x, int y) const {
        if (x < header_width || y < lane_top()) return {};
        const auto& tracks = state.view.project->tracks;
        const auto index = lane_at(y);
        if (index >= static_cast<int>(tracks.size())) return {};
        if (y >= band_top(index)) return {};
        const auto& track = tracks[static_cast<std::size_t>(index)];
        for (auto it = track.clips.rbegin(); it != track.clips.rend(); ++it) {
            const auto left = header_width + timeline.x(it->start.value);
            const auto right = std::max(left + 3, header_width + timeline.x(it->start.value + it->length.value));
            if (x >= left && x <= right) return {&track, &*it, find_source(*state.view.project, it->source)};
        }
        return {};
    }

    struct AutomationDrag {
        Revision base;
        std::uint64_t generation;
        std::uint64_t channel;
        AutomationTarget target;
        std::vector<AutomationPoint> points;
        std::size_t index;
        bool changed;
        bool band{}; // In a lane of its own, or over the clips in automation mode.
        std::optional<std::pair<int, int>> bend{}; // The mouse row and curve where a Shift+drag on a segment began.
    };
    std::optional<AutomationDrag> automation_drag;
    std::optional<AutomationChannel> automation_channel(std::uint64_t id) const;
    // Where the dragged lane is now, after any relayout.
    std::optional<EnvelopeBox> automation_box(const AutomationDrag&) const;
    AutomationTarget automation_target(const AutomationChannel&) const;
    // The values at the bottom and top of a lane, and how the space between them divides.
    struct AutomationBounds { int first, second; ParameterScale scale{}; };
    const ParameterDescriptor* automation_descriptor(const AutomationChannel&, const AutomationTarget&) const;
    AutomationBounds automation_bounds(const AutomationChannel&, const AutomationTarget&) const;
    int automation_default(const AutomationChannel&, const AutomationTarget&) const;
    float automation_y(int value, AutomationBounds bounds, EnvelopeBox) const;
    int automation_value_at(int y, AutomationBounds bounds, EnvelopeBox) const;
    void paint_automation(juce::Graphics&, const Palette&, const Track&, int lane) const;
    void paint_envelope(juce::Graphics&, const Palette&, const AutomationChannel&, const AutomationTarget&, EnvelopeBox, bool label) const;
    void paint_band(juce::Graphics&, const Palette&, const AutomationChannel&, const AutomationTarget&, EnvelopeBox) const;
    void paint_band_header(juce::Graphics&, const Palette&, const AutomationChannel&, const AutomationTarget&, EnvelopeBox) const;
    void automation_mouse(const juce::MouseEvent&, const AutomationChannel&, const AutomationTarget&, EnvelopeBox, bool band);
    void automation_move(const juce::MouseEvent&);
    void automation_release();
    void automation_menu(const AutomationChannel&, juce::Point<int>);

    void paint_timing(juce::Graphics&, const Palette&) const;
    void paint_patterns(juce::Graphics&, const Palette&) const;
    void pattern_mouse(const juce::MouseEvent&);
    void timing_mouse(const juce::MouseEvent&);
    void paint_ruler_markers(juce::Graphics&, const Palette&) const;
    std::pair<Tick, std::uint64_t> timing_target(bool tempo, int pixel) const;
    void ruler_menu(const juce::MouseEvent&);
    void ruler_edit(const juce::MouseEvent&);
    void timing_menu(bool tempo, Tick, std::uint64_t id, juce::Point<int> screen);
    void timing_dialog(bool tempo, Tick, std::uint64_t id, Revision, std::uint64_t generation);

    void paint_sections(juce::Graphics&, const Palette&) const;
    const Marker* hit_marker(int x) const;
    std::pair<Tick, Tick> new_section_range(Tick at) const;
    void section_mouse(const juce::MouseEvent&);
    void section_drag(const juce::MouseEvent&);
    void section_release();
    void section_menu(std::optional<Marker>, Tick at, juce::Point<int> screen);
    void section_dialog(std::optional<Marker>, Tick start, Tick length);

    void paint_region(juce::Graphics& g, const Palette& p, const Track& track, const AudioRegion& region, int lane,
                      Tick start, std::uint64_t offset, std::uint64_t frames, bool active, float opacity) const {
        const auto* asset = find_asset(*state.view.project, region.asset);
        if (!asset) return;
        const auto& meta = asset->metadata;
        const auto& c = clock(meta.rate);
        const auto played = played_frames(frames, region.stretch);
        const auto left = timeline.x(start.value);
        const auto right = std::max(left + 3, timeline.x(region_end_tick(start, played, meta.rate).value));
        const auto width = static_cast<float>(getWidth() - header_width);
        if (right < 0 || left >= width) return;
        const auto lane_height = track_height(lane);
        if (lane_height == 0) return;
        const auto y = static_cast<float>(row(lane) + (lane_height > compact_height ? 2 : 1));
        const auto h = static_cast<float>(std::max(1, lane_height - (lane_height > compact_height ? 4 : 2)));
        const auto tint = region.colour ? juce::Colour(0xff000000u | region.colour) : track_colour(track.id.value);
        if (region.muted) opacity *= 0.45f;
        const juce::Rectangle<float> box{left, y, right - left, h};
        if (lane_height <= compact_height) {
            g.setColour(tint.withAlpha((active ? 0.9f : 0.6f) * opacity));
            g.fillRect(box);
            return;
        }
        juce::Graphics::ScopedSaveState save(g);
        g.reduceClipRegion(box.getSmallestIntegerContainer());
        g.setColour(p.well.interpolatedWith(tint, active ? 0.34f : 0.22f).withAlpha(opacity));
        g.fillRect(box);
        const bool header = lane_height >= header_lane;
        const auto takes = start == region.start && frames == region.frames ? take_switch(region, lane) : std::nullopt; // Not while it is dragged.
        if (header) {
            g.setColour(tint.withAlpha(0.38f * opacity));
            g.fillRect(box.withHeight(16.0f));
            const auto name_left = static_cast<int>(std::max(left, 0.0f)) + 5;
            if (right - left > 36)
                text(g, (asset->content ? juce::String(asset->name) : juce::String("Missing audio")) +
                        (region.muted ? "  [muted]" : "") + (region.reversed ? "  [reversed]" : "") +
                        (region.group ? "  [group " + juce::String(static_cast<int>(region.group)) + "]" : juce::String()) +
                        (region.gain != 0 && !region.muted ? "  " + juce::String(region.gain / 100.0, 1) + " dB" : juce::String()) +
                        (region.take_gain != 0 ? "  [norm " + juce::String(region.take_gain / 100.0, 1) + " dB]" : juce::String()) +
                        (region.pitch ? "  " + juce::String(region.pitch > 0 ? "+" : "") + juce::String(region.pitch / 100.0, region.pitch % 100 ? 2 : 1) + " st" : juce::String()) +
                        (region.stretch != unit_stretch ? "  " + juce::String(region.stretch / 10'000.0, 1) + "%" : juce::String()) +
                        (region.takes.empty() || takes ? juce::String() : "  " + take_label(region)),
                     {name_left, static_cast<int>(y), takes ? std::min(300, takes->getX() - header_width - name_left - 4) : 300, 15},
                     (asset->content ? p.ink : p.danger).withAlpha(opacity), 12, true);
        }
        g.setColour((active ? p.accent : tint).withAlpha(active ? opacity : opacity * 0.75f));
        g.drawRect(box, active ? 2.0f : 0.8f);
        paint_fades(g, p, region, start, played, meta.rate, box, opacity);
        paint_snap_point(g, p, region, start, offset, frames, meta.rate, box, opacity);
        if (takes)
            VariantSwitch::paint(g, p, takes->translated(-header_width, 0), take_label(region),
                                 switch_hover.first == region.id ? switch_hover.second : VariantSwitch::Part::none, opacity);
        if (!asset->content) return;
        const auto top = y + (header ? 17.0f : 2.0f);
        const auto height = h - (header ? 19.0f : 4.0f);
        if (height < 4) return;
        const auto channels = meta.channels;
        const bool split_channels = channels == 2 && height >= 56;
        const auto band = split_channels ? height / 2 : height;
        const auto origin = static_cast<double>(c.frame(start).value);
        const auto speed = static_cast<double>(unit_stretch) / region.stretch;
        const auto stop = static_cast<double>(offset + frames);
        const auto from = std::max(0.0f, std::floor(left)), to = std::min(width, std::ceil(right));
        const auto asset_frame = [&](double pixel) { return (frame_at(c, timeline.tick_at(pixel)) - origin) * speed + static_cast<double>(offset); };
        const auto peak = tint.interpolatedWith(p.ink, 0.42f).withAlpha(0.92f * opacity);
        const auto body = tint.interpolatedWith(p.ink, 0.78f).withAlpha(opacity);
        const auto per_pixel = asset_frame(from + 1) - asset_frame(from);
        const auto& content = *asset->content;
        // Reversed items draw their window mirrored; item gain scales the drawn level.
        const auto mirror = 2 * offset + frames;
        const auto level = region.muted ? 1.0f : region.gain <= silent_gain ? 0.0f : std::pow(10.0f, static_cast<float>(region.gain) / 2000.0f);
        for (unsigned band_index = 0; band_index < (split_channels ? 2u : 1u); ++band_index) {
            const auto centre = top + band * (static_cast<float>(band_index) + 0.5f);
            const auto scale = band * 0.5f - 1.0f;
            g.setColour(tint.withAlpha(0.35f * opacity));
            g.drawHorizontalLine(static_cast<int>(centre), left, right);
            const auto summarize = [&](std::uint64_t a, std::uint64_t b) {
                if (region.reversed) std::tie(a, b) = std::pair{mirror - b, mirror - a};
                auto result = [&] {
                    if (split_channels || channels == 1) return content.summarize(split_channels ? band_index : 0, a, b);
                    const auto l = content.summarize(0, a, b), r = content.summarize(1, a, b);
                    return WaveformSummary{std::min(l.low, r.low), std::max(l.high, r.high),
                                           std::sqrt((l.rms * l.rms + r.rms * r.rms) * 0.5f)};
                }();
                result.low *= level;
                result.high *= level;
                result.rms *= level;
                return result;
            };
            if (per_pixel < 0.5) {
                // Sample level: connect individual frames and mark them once they are far apart.
                const auto first = static_cast<std::uint64_t>(std::max(static_cast<double>(offset), std::floor(asset_frame(from))));
                const auto last = static_cast<std::uint64_t>(std::max(0.0, std::min(stop, std::ceil(asset_frame(to)) + 1)));
                juce::Path line;
                g.setColour(peak);
                for (auto frame = first; frame < last; ++frame) {
                    const auto value = summarize(frame, frame + 1).high;
                    const auto x = from + static_cast<float>((static_cast<double>(frame) - asset_frame(from)) / per_pixel);
                    const auto point = centre - std::clamp(value, -1.0f, 1.0f) * scale;
                    if (frame == first) line.startNewSubPath(x, point);
                    else line.lineTo(x, point);
                    if (per_pixel < 0.12) g.fillEllipse(x - 2, point - 2, 4, 4);
                }
                g.strokePath(line, juce::PathStrokeType(1.3f));
                continue;
            }
            for (auto x = from; x < to; x += 1.0f) {
                const auto a = std::clamp(asset_frame(x), static_cast<double>(offset), stop);
                const auto b = std::clamp(asset_frame(x + 1), static_cast<double>(offset), stop);
                const auto first = static_cast<std::uint64_t>(a);
                if (first >= offset + frames) break;
                const auto last = std::min(offset + frames, std::max(first + 1, static_cast<std::uint64_t>(std::ceil(b))));
                const auto summary = summarize(first, last);
                const auto high = centre - std::clamp(summary.high, -1.0f, 1.0f) * scale;
                const auto low = centre - std::clamp(summary.low, -1.0f, 1.0f) * scale;
                g.setColour(peak);
                g.fillRect(x, high, 1.0f, std::max(1.0f, low - high));
                const auto rms = std::min(1.0f, summary.rms) * scale;
                g.setColour(body);
                g.fillRect(x, centre - rms, 1.0f, std::max(1.0f, 2 * rms));
            }
        }
    }

    void paint_clip(juce::Graphics& g, const Palette& p, const Track& track, const MidiClip& clip,
                    int lane, std::int64_t start, std::int64_t length, bool active, float opacity) const {
        const auto x = timeline.x(start);
        const auto right = timeline.x(start + length);
        if (right < 0 || x >= getWidth() - header_width) return;
        const auto lane_height = track_height(lane);
        if (lane_height == 0) return;
        const auto width = std::max(3.0f, right - x);
        const auto tint = track_colour(track.id.value);
        if (lane_height <= compact_height) {
            g.setColour(tint.withAlpha((active ? 0.9f : 0.6f) * opacity));
            g.fillRect(juce::Rectangle<float>{x + 1, static_cast<float>(row(lane) + 1), width - 2, static_cast<float>(lane_height - 2)});
            return;
        }
        const auto y = static_cast<float>(row(lane) + 2);
        const auto h = static_cast<float>(lane_height - 4);
        const juce::Rectangle<float> box{x + 1, y, width - 2, h};
        g.setColour(p.well.interpolatedWith(tint, active ? 0.40f : hover == clip.id ? 0.31f : 0.24f).withAlpha(opacity));
        g.fillRect(box);
        g.setColour(tint.withAlpha(0.34f * opacity));
        g.fillRect(box.withHeight(std::min(18.0f, h)));
        g.setColour(tint.withAlpha(opacity));
        g.fillRect(box.getX() + 1, box.getY() + 3, 2.0f, std::max(1.0f, h - 6));
        g.setColour((active ? p.accent : tint).withAlpha(active ? opacity : opacity * 0.75f));
        g.drawRect(box, active ? 2.0f : 0.8f);
        juce::Graphics::ScopedSaveState guard(g);
        g.reduceClipRegion(box.getSmallestIntegerContainer().reduced(3));
        const auto linked = state.uses(clip.source) > 1;
        const auto label = linked ? juce::String("Linked  /  ") + juce::String(clip.name) : juce::String(clip.name);
        if (width > 24) text(g, label, {static_cast<int>(x + 8), static_cast<int>(y + 1),
              static_cast<int>(std::min(width, 420.0f)) - 12, 17}, p.ink.withAlpha(opacity), 12, true);
        const auto notes_height = std::max(4.0f, h - 25);
        g.setColour(tint.interpolatedWith(p.ink, 0.3f).withAlpha(0.85f * opacity));
        const auto& notes = source_of(*state.view.project, clip).notes;
        const auto step = std::max(std::size_t{1}, (notes.size() + 255) / 256);
        for (std::size_t i = 0; i < notes.size(); i += step) {
            const auto& note = notes[i];
            auto nx = timeline.x(start + note.data.start.value);
            auto ex = timeline.x(start + note.data.start.value + note.data.duration.value);
            const float ny = y + 17 + (84.0f - std::clamp(static_cast<float>(note.data.pitch), 36.0f, 84.0f)) / 48.0f * notes_height;
            if (ex >= 0 && nx < getWidth() - header_width) g.fillRect(nx, ny, std::max(1.0f, ex - nx), 2.3f);
        }
    }

    // Sets a fade on both sides of every overlap between this region and the others on its track.
    void crossfade(const Track& track, const AudioRegion& region) {
        const auto* asset = find_asset(*state.view.project, region.asset);
        if (!asset) return;
        const auto end = region_end_tick(region.start, played_frames(region), asset->metadata.rate);
        auto fade_in = region.fade_in, fade_out = region.fade_out;
        std::vector<Command> commands;
        const auto frames_in = [&](const AudioRegion& item, unsigned rate, Tick from, Tick to) {
            const auto& c = clock(rate);
            return std::min(played_frames(item), c.frame(to).value - c.frame(from).value);
        };
        for (const auto& other : track.regions) {
            if (other.id == region.id) continue;
            const auto* media = find_asset(*state.view.project, other.asset);
            if (!media) continue;
            const auto other_end = region_end_tick(other.start, played_frames(other), media->metadata.rate);
            const Tick from{std::max(region.start.value, other.start.value)}, to{std::min(end.value, other_end.value)};
            if (from.value >= to.value) continue;
            if (other.start.value <= region.start.value) {
                // The other region comes first: it fades out while this one fades in.
                fade_in = frames_in(region, asset->metadata.rate, from, to);
                const auto out = std::min(frames_in(other, media->metadata.rate, from, to), played_frames(other) - other.fade_in);
                commands.emplace_back(SetRegionFades{other.id, other.fade_in, out});
            } else {
                fade_out = frames_in(region, asset->metadata.rate, from, to);
                const auto in = std::min(frames_in(other, media->metadata.rate, from, to), played_frames(other) - other.fade_out);
                commands.emplace_back(SetRegionFades{other.id, in, other.fade_out});
            }
        }
        if (commands.empty()) {
            if (report) report("This audio item does not overlap another item on its track. Move the items so they overlap before crossfading.");
            return;
        }
        fade_in = std::min(fade_in, played_frames(region));
        fade_out = std::min(fade_out, played_frames(region) - fade_in);
        commands.emplace_back(SetRegionFades{region.id, fade_in, fade_out});
        state.commit(commands, state.view.revision);
    }

public:
    // Opens the F2 item properties next to a point in this component.
    void item_properties(AudioRegionId region, juce::Point<int> anchor) {
        if (!find_region(*state.view.project, region)) return;
        auto panel = std::make_unique<ItemProperties>(state, theme, region, item_sound);
        panel->report = report;
        item_panel = panel.get();
        auto& box = juce::CallOutBox::launchAsynchronously(std::move(panel), {anchor.x, anchor.y, 1, 1}, this);
        box.setTitle("Item Properties");
    }
    // Where a copy after the item goes: at its end, or with its snap point on the grid (ADR-097).
    Tick copy_place(const AudioRegion& item) const {
        const auto end = region_end(*state.view.project, item).value;
        if (!item.snap) return {end};
        return {snapped(end + region_anchor(*state.view.project, item).value - item.start.value)};
    }
    void repeat_item(AudioRegionId region, juce::Point<int> anchor) {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        const auto bar = state.meter().position(item->start).meter.bar_ticks();
        auto panel = std::make_unique<RepeatPanel>(theme, bar, snap_bars ? bar : snap);
        const auto guard = juce::Component::SafePointer<Arrangement>(this);
        panel->apply = [guard, region](const RepeatPanel::Repeat& repeat) {
            if (!guard) return true;
            try {
                guard->state.commit({RepeatAudioRegion{region, repeat.count, repeat.step, repeat.pitch, repeat.gain}});
                return true;
            } catch (const std::exception& e) {
                if (guard->report) guard->report(error_text(e));
                return false;
            }
        };
        juce::CallOutBox::launchAsynchronously(std::move(panel), {anchor.x, anchor.y, 1, 1}, this).setTitle("Repeat Item");
    }
    // The part of the item inside the time selection, in source frames (ADR-098).
    std::optional<FrameRange> selected_part(const AudioRegion& item) const {
        const auto* asset = find_asset(*state.view.project, item.asset);
        if (!asset || !time_selection) return {};
        const auto& c = clock(asset->metadata.rate);
        const auto origin = c.frame(item.start).value;
        const auto inside = [&](Tick tick) {
            const auto at = c.frame(tick).value;
            return at <= origin ? std::uint64_t{} : std::min(source_frames(at - origin, item.stretch), item.frames);
        };
        const auto first = inside(time_selection->first), last = inside(time_selection->second);
        if (first >= last || last - first == item.frames) return {};
        if (item.reversed) return FrameRange{item.offset + item.frames - last, item.offset + item.frames - first};
        return FrameRange{item.offset + first, item.offset + last};
    }
    std::vector<const InstrumentProvider*> item_instruments() const {
        auto result = state.devices.instruments();
        std::erase_if(result, [](const InstrumentProvider* provider) { return !provider->from_audio; });
        return result;
    }
    // A new track whose instrument plays the item or the selected part of it. Says what the instrument could not take over.
    void instrument_from_item(const AudioRegion& item, std::size_t choice, bool slices) {
        const auto makers = item_instruments();
        if (choice >= makers.size()) return;
        const auto part = selected_part(item);
        const ItemInstrumentRequest request{item.id, std::string(makers[choice]->id), part ? part->start : 0, part ? part->end - part->start : 0, slices};
        const auto plan = plan_item_instrument(*state.view.project, state.devices, request);
        const auto ids = state.commit({AddInstrumentFromItem{request.region, request.type, request.offset, request.frames, request.slices}});
        state.selection.choose(TrackId{ids.front()}, {}, false);
        state.publish();
        auto message = juce::String(std::string(makers[choice]->name)) + " made. ";
        message += plan.instrument.root ? "It sounds as the item on key " + note_name(*plan.instrument.root) + "."
                                        : juce::String("No stable pitch, so no key is the original one.");
        for (const auto& left : plan.instrument.left_out) message += " " + juce::String::fromUTF8(left.why.c_str()) + ".";
        if (report) report(message);
    }
    ItemSound item_sound; // Set by the workspace. Outlives the panel.
    juce::Component::SafePointer<ItemProperties> item_panel;

    // Joins neighbouring regions of one asset whose source windows continue each other, as split left them.
    int heal_splits(const Track& track) {
        auto items = track.regions;
        std::ranges::sort(items, {}, [](const AudioRegion& r) { return r.start.value; });
        std::vector<Command> commands;
        int healed = 0;
        for (std::size_t i = 0; i < items.size();) {
            auto merged = items[i];
            auto j = i + 1;
            if (const auto* asset = find_asset(*state.view.project, merged.asset)) {
                const auto& c = clock(asset->metadata.rate);
                while (j < items.size()) {
                    const auto& next = items[j];
                    const bool same = next.asset == merged.asset && next.gain == merged.gain && next.muted == merged.muted &&
                                      next.reversed == merged.reversed && next.colour == merged.colour &&
                                      next.group == merged.group && next.take_gain == merged.take_gain &&
                                      next.stretch == merged.stretch && next.pitch == merged.pitch;
                    // A stretched cut rounds to whole source frames, at most half of one on each side.
                    const auto gap = static_cast<std::int64_t>(c.frame(next.start).value) -
                                     static_cast<std::int64_t>(c.frame(merged.start).value + played_frames(merged));
                    const bool adjacent = std::abs(gap) <= (merged.stretch == unit_stretch ? 0 : merged.stretch / unit_stretch + 1);
                    const bool continuous = merged.reversed ? next.offset + next.frames == merged.offset
                                                            : merged.offset + merged.frames == next.offset;
                    if (!same || !adjacent || !continuous) break;
                    commands.emplace_back(RemoveAudioRegion{next.id});
                    if (merged.reversed) merged.offset = next.offset;
                    merged.frames += next.frames;
                    merged.fade_out = next.fade_out;
                    ++j;
                    ++healed;
                }
            }
            if (j > i + 1) {
                commands.emplace_back(TrimAudioRegion{merged.id, merged.start, merged.offset, merged.frames});
                const auto played = played_frames(merged), fade_in = std::min(merged.fade_in, played);
                commands.emplace_back(SetRegionFades{merged.id, fade_in, std::min(merged.fade_out, played - fade_in)});
            }
            i = j;
        }
        if (commands.empty()) {
            if (report) report("No splits to heal on this track.");
            return 0;
        }
        state.commit(commands, state.view.revision);
        return healed;
    }

    // Adds or removes every item of the region's group in the selection.
    void select_group(const AudioRegion& region, bool selected) {
        if (!region.group) return;
        for (const auto& track : state.view.project->tracks)
            for (const auto& member : track.regions)
                if (member.group == region.group) {
                    if (selected) state.selection.regions.insert(member.id);
                    else state.selection.regions.erase(member.id);
                }
    }

    // Sets the take gain of each selected audio item so its peak reaches 0 dBFS, or resets it (ADR-034).
    std::size_t normalize_selection(bool reset) {
        std::vector<Command> commands;
        for (const auto id : state.selection.regions)
            if (const auto* region = find_region(*state.view.project, id))
                commands.emplace_back(SetTakeGain{id, reset ? 0 : normalized_take_gain(*state.view.project, *region)});
        if (commands.empty()) {
            if (report) report("Select audio items to normalize.");
            return 0;
        }
        state.commit(commands, state.view.revision);
        return commands.size();
    }

    // The switch between the takes of an item, in its header at the right end that is in view. None without other takes or room.
    std::optional<juce::Rectangle<int>> take_switch(const AudioRegion& region, int lane) const {
        const auto* asset = find_asset(*state.view.project, region.asset);
        if (region.takes.empty() || !asset || track_height(lane) < header_lane) return {};
        const auto end = region_end_tick(region.start, played_frames(region), asset->metadata.rate).value;
        const auto left = std::max(0.0f, timeline.x(region.start.value)) + static_cast<float>(header_width);
        const auto right = std::min(static_cast<float>(getWidth()), static_cast<float>(header_width) + timeline.x(end));
        if (right - left < static_cast<float>(VariantSwitch::width + 24)) return {};
        return juce::Rectangle<int>(static_cast<int>(right) - VariantSwitch::width - 10, row(lane) + 3, VariantSwitch::width, VariantSwitch::height);
    }

    static juce::String take_label(const AudioRegion& region) {
        return juce::String(static_cast<int>(region.take) + 1) + "/" + juce::String(static_cast<int>(region.takes.size()) + 1);
    }

    // The item and the items grouped with it, such as the other microphones of the same drum kit.
    std::set<AudioRegionId> with_group(AudioRegionId id) const {
        std::set<AudioRegionId> items{id};
        const auto* item = find_region(*state.view.project, id);
        if (item && item->group)
            for (const auto& track : state.view.project->tracks)
                for (const auto& region : track.regions)
                    if (region.group == item->group) items.insert(region.id);
        return items;
    }

    // Makes the next take active on every given item that has alternates (ADR-034).
    std::size_t cycle_takes(const std::set<AudioRegionId>& items, bool backwards = false) {
        std::vector<Command> commands;
        for (const auto id : items)
            if (const auto* region = find_region(*state.view.project, id); region && !region->takes.empty()) {
                const auto count = static_cast<std::uint32_t>(region->takes.size() + 1);
                commands.emplace_back(SelectTake{id, (region->take + (backwards ? count - 1 : 1)) % count});
            }
        if (commands.empty()) {
            if (report) report("Select items with several takes. Implode Items into Takes creates them.");
            return 0;
        }
        state.commit(commands, state.view.revision);
        return commands.size();
    }

    void choose_take(AudioRegionId item, std::uint32_t index) {
        std::vector<Command> commands;
        for (const auto id : with_group(item))
            if (const auto* region = find_region(*state.view.project, id); region && region->take != index && index <= region->takes.size())
                commands.emplace_back(SelectTake{id, index});
        if (!commands.empty()) state.commit(commands, state.view.revision);
    }

    // VARIANT-002 (ADR-118): the variants of tracks and parts.
    struct Listening {
        VariantPlace place;
        bool covers(TrackId track) const { return place.covers(track); }
    };
    std::optional<Listening> hearing_original; // While O is held. Set by the owner, which plays it.
    std::optional<VariantPlace> selected_place() const;
    std::optional<VariantPlace> version_place() const;
    std::optional<juce::Rectangle<int>> track_switch(int index) const;
    std::optional<juce::Rectangle<int>> track_plus(int index) const;
    std::optional<juce::Rectangle<int>> part_switch(const Part&, int index) const;
    std::optional<juce::Rectangle<int>> row_switch(const Part&) const; // The pattern row.
    std::optional<juce::Rectangle<int>> section_switch(const Marker&) const;
    std::optional<juce::Rectangle<int>> section_plus(const Marker&) const;
    void try_variant();
    void try_variant(const VariantPlace&);
    void choose_variant(const VariantPlace&, VariantId);
    void choose_place(const VariantPlace& place) { chosen_place = place; repaint(); } // V, T and O are about it.
    std::optional<VariantPlace> versions_here() const { return chosen_place ? chosen_place : version_place(); }
    void compare_with(const VariantPlace&, VariantId);
    void put_away(const VariantPlace&, VariantId);
    void rename_variant(VariantId);
    juce::PopupMenu away_menu(const VariantPlace&);
    std::function<void(const VariantPlace&)> open_versions; // The tray of the owner.
    std::function<void()> place_changed;
    void step_version(bool backwards);
    juce::PopupMenu variant_menu(const VariantPlace&);

    // Turns the selected items of each track into takes of one item: the earliest, longest item keeps its place
    // and every other item that covers its time span becomes an alternate take aligned to the same position.
    std::size_t implode_takes() {
        const auto& project = *state.view.project;
        std::vector<Command> commands;
        std::size_t skipped = 0;
        for (const auto& track : project.tracks) {
            std::vector<const AudioRegion*> picked;
            for (const auto& region : track.regions)
                if (state.selection.regions.contains(region.id)) picked.push_back(&region);
            if (picked.size() < 2) continue;
            std::ranges::sort(picked, [](const AudioRegion* a, const AudioRegion* b) {
                return a->start.value != b->start.value ? a->start.value < b->start.value : a->frames > b->frames;
            });
            const auto& base = *picked.front();
            const auto* media = find_asset(project, base.asset);
            if (!media) continue;
            const auto& c = clock(media->metadata.rate);
            const auto base_frame = static_cast<std::int64_t>(c.frame(base.start).value);
            for (std::size_t i = 1; i < picked.size(); ++i) {
                const auto& other = *picked[i];
                const auto* source = find_asset(project, other.asset);
                const auto shift = base_frame - static_cast<std::int64_t>(c.frame(other.start).value);
                const auto offset = static_cast<std::int64_t>(other.offset) + shift;
                if (!source || source->metadata.rate != media->metadata.rate || other.reversed || offset < 0 ||
                    other.stretch != unit_stretch || base.stretch != unit_stretch || other.pitch != base.pitch ||
                    static_cast<std::uint64_t>(offset) + base.frames > source->metadata.frames) {
                    ++skipped;
                    continue;
                }
                commands.emplace_back(AddTake{base.id, other.asset, static_cast<std::uint64_t>(offset), false});
                commands.emplace_back(RemoveAudioRegion{other.id});
            }
        }
        if (commands.empty()) {
            if (report) report("Select two or more overlapping audio items on one track to implode them into takes.");
            return 0;
        }
        state.commit(commands, state.view.revision);
        if (skipped && report) report(juce::String(static_cast<int>(skipped)) + " items did not cover the take span and were left in place.");
        return commands.size() / 2;
    }

    // Puts the selected audio items in a new group, or removes them from their groups. Returns the item count.
    std::size_t group_selection(bool group) {
        const auto& selected = state.selection.regions;
        if (group && selected.size() < 2) {
            if (report) report("Select two or more audio items to group them.");
            return 0;
        }
        std::uint32_t next = 0;
        for (const auto& track : state.view.project->tracks)
            for (const auto& region : track.regions) next = std::max(next, region.group);
        std::vector<Command> commands;
        for (const auto id : selected)
            if (const auto* region = find_region(*state.view.project, id); region && (group || region->group))
                commands.emplace_back(SetRegionGroup{id, group ? next + 1 : 0});
        if (commands.empty()) {
            if (report) report("The selected items are not grouped.");
            return 0;
        }
        state.commit(commands, state.view.revision);
        return commands.size();
    }

private:
    struct SwitchHit {
        VariantPlace place;
        VariantSwitch::Part part;
        bool plus;
        bool operator==(const SwitchHit&) const = default;
    };
    std::optional<SwitchHit> variant_hover;
    std::optional<VariantPlace> chosen_place; // The last place that was switched, until the user points elsewhere.
    bool tried{};
    juce::String variant_label(const VariantChoice&, int room, bool original) const;
    std::optional<SwitchHit> variant_switch_at(juce::Point<int>) const;
    void paint_track_switch(juce::Graphics&, const Palette&, int index) const;
    void paint_parts(juce::Graphics&, const Palette&) const;
    void paint_part(juce::Graphics&, const Palette&, const Part&, float bottom, std::optional<juce::Rectangle<int>> area) const;
    int switch_width(const VariantPlace&) const;
    std::string section_variant_name(const VariantPlace&) const;
    void follow_pattern(const Project& before);
    void step_variant(const VariantPlace&, bool backwards, bool header);
    bool variant_mouse(const juce::MouseEvent&);
    template<class Action> void perform(Action action) {
        try { action(); } catch (const std::exception& e) { if (report) report(error_text(e)); }
    }

    // The takes of an item by name, below its switch. The grouped items follow where they have the same take.
    void take_menu(AudioRegionId region) {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        juce::PopupMenu m;
        for (std::uint32_t i = 0; i <= item->takes.size(); ++i) {
            const auto asset = i == item->take ? item->asset : item->takes[i - (i > item->take ? 1 : 0)].asset;
            const auto* media = find_asset(*state.view.project, asset);
            m.addItem(static_cast<int>(i) + 1, juce::String(static_cast<int>(i) + 1) + ": " + (media ? juce::String(media->name) : "Missing audio"),
                      true, i == item->take);
        }
        const auto guard = juce::Component::SafePointer<Arrangement>(this);
        const auto revision = state.view.revision;
        const auto generation = state.generation;
        m.showMenuAsync({}, [guard, region, revision, generation](int result) {
            if (!result || !guard || guard->state.generation != generation || guard->state.view.revision != revision) return;
            guard->perform([&] { guard->choose_take(region, static_cast<std::uint32_t>(result - 1)); });
        });
    }

    void region_menu(AudioRegionId region, juce::Point<int> anchor) {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        juce::PopupMenu m;
        m.addItem(6, "Item Properties...    F2");
        m.addSeparator();
        m.addItem(1, "Split at Playhead    S", static_cast<bool>(split));
        m.addItem(9, "Heal Splits on Track");
        m.addItem(2, "Duplicate Item");
        m.addItem(19, "Repeat...");
        juce::PopupMenu accent;
        accent.addItem(20, "Set at Playhead", played_offset(*item, playhead).has_value());
        accent.addItem(21, "Clear", item->snap != 0);
        m.addSubMenu("Snap Point", accent);
        // Any instrument that can play part of a recording. The menu knows only what it declares (ADR-098).
        const auto part = selected_part(*item);
        const auto makers = item_instruments();
        juce::PopupMenu instruments;
        for (std::size_t i = 0; i < makers.size(); ++i) {
            const juce::String name(std::string(makers[i]->name));
            instruments.addItem(300 + 2 * static_cast<int>(i), name);
            if (makers[i]->from_audio->slices) instruments.addItem(301 + 2 * static_cast<int>(i), name + ", One Key per Hit");
        }
        const auto* recording = find_asset(*state.view.project, item->asset);
        m.addSubMenu(part ? "New Instrument from Selection" : "New Instrument from Item", instruments,
                     !makers.empty() && recording && recording->content);
        m.addItem(7, "Mute Item", true, item->muted);
        m.addItem(8, "Reverse Item", true, item->reversed);
        juce::PopupMenu takes;
        takes.addItem(15, "Delete Active Take", !item->takes.empty());
        takes.addItem(16, "Crop to Active Take", !item->takes.empty());
        takes.addItem(17, "Implode Items into Takes", state.selection.regions.size() > 1);
        m.addSubMenu("Takes", takes);
        m.addItem(22, "New Variant    V");
        m.addItem(12, "Normalize Item");
        m.addItem(13, "Reset Take Gain", item->take_gain != 0);
        m.addItem(18, "Render to Audio...", static_cast<bool>(render_audio));
        m.addItem(10, "Group Items    Ctrl+G", state.selection.regions.size() > 1);
        m.addItem(11, "Remove Items from Group    Ctrl+Shift+G", item->group != 0);
        juce::PopupMenu colours;
        for (std::size_t i = 0; i < ItemProperties::colours.size(); ++i)
            colours.addItem(100 + static_cast<int>(i), i == 0 ? juce::String("Track Color") : "Color " + juce::String(static_cast<int>(i)),
                            true, item->colour == ItemProperties::colours[i]);
        m.addSubMenu("Item Color", colours);
        m.addSeparator();
        m.addItem(4, "Crossfade with Overlapping Items");
        m.addItem(5, "Remove Fades");
        m.addItem(3, "Delete Item");
        const auto guard = juce::Component::SafePointer<Arrangement>(this);
        const auto revision = state.view.revision;
        const auto generation = state.generation;
        m.showMenuAsync({}, [guard, region, revision, generation, anchor](int result) {
            if (!guard || guard->state.generation != generation || guard->state.view.revision != revision) return;
            auto& w = guard->state;
            guard->perform([&] {
                const Track* owner{};
                const auto* found = find_region(*w.view.project, region, &owner);
                if (!found) return;
                if (result == 1 && guard->split) guard->split();
                else if (result == 2) {
                    // One operation copies the fades, the takes and every other property.
                    const auto ids = w.commit({DuplicateAudioRegion{region, owner->id, guard->copy_place(*found)}});
                    w.selection.choose_region(owner->id, AudioRegionId{ids.front()}, false);
                    w.publish();
                } else if (result == 3) w.commit({RemoveAudioRegion{region}});
                else if (result == 4) guard->crossfade(*owner, *found);
                else if (result == 5) w.commit({SetRegionFades{region, 0, 0}});
                else if (result == 6) guard->item_properties(region, anchor);
                else if (result == 7) w.commit({SetRegionProperties{region, found->gain, !found->muted, found->reversed, found->colour}});
                else if (result == 8) w.commit({SetRegionProperties{region, found->gain, found->muted, !found->reversed, found->colour}});
                else if (result == 18 && guard->render_audio) guard->render_audio(owner->id, true);
                else if (result == 19) guard->repeat_item(region, anchor);
                else if (result == 20) {
                    if (const auto snap = guard->played_offset(*found, guard->playhead)) w.commit({SetRegionSnap{region, *snap}});
                } else if (result == 21) w.commit({SetRegionSnap{region, 0}});
                else if (result == 22) guard->try_variant();
                else if (result == 9) guard->heal_splits(*owner);
                else if (result == 10 || result == 11) guard->group_selection(result == 10);
                else if (result == 12 || result == 13) guard->normalize_selection(result == 13);
                else if (result == 15) w.commit({RemoveTake{region, found->take, false}});
                else if (result == 16) w.commit({RemoveTake{region, 0, true}});
                else if (result == 17) guard->implode_takes();
                else if (result >= 300) guard->instrument_from_item(*found, static_cast<std::size_t>(result - 300) / 2, result % 2 != 0);
                else if (result >= 100 && result < 100 + static_cast<int>(ItemProperties::colours.size()))
                    w.commit({SetRegionProperties{region, found->gain, found->muted, found->reversed,
                                                  ItemProperties::colours[static_cast<std::size_t>(result - 100)]}});
            });
        });
    }

    void menu(TrackId track, ClipId clip, juce::Point<int> anchor) {
        juce::PopupMenu m;
        if (clip.value != 0) {
            m.addItem(1, "Open Piano Roll");
            m.addItem(11, "Split at Playhead    S", static_cast<bool>(split));
            m.addItem(5, "Clip Properties...");
            m.addItem(2, "Duplicate Independently");
            m.addItem(6, "Duplicate Linked");
            m.addItem(7, "Make Unique");
            m.addItem(14, "New Variant    V");
            m.addItem(12, "Render to Audio...", static_cast<bool>(render_audio));
            m.addItem(3, "Delete Clip");
        } else {
            m.addItem(8, "Add Subtrack...");
            const auto& tracks = state.view.project->tracks;
            const auto item = std::ranges::find(tracks, track, &Track::id);
            if (item != tracks.end() && item->parent.value) m.addItem(10, "Move to Top Level");
            if (item != tracks.end() && !item->regions.empty()) m.addItem(9, "Remove Audio from Track");
            m.addItem(12, "Render to Audio...", static_cast<bool>(render_audio));
            m.addItem(5, "Track Properties...");
            m.addItem(14, "New Variant    V");
            if (const auto place = whole_track(track); !choice_at(*state.view.project, place).away.empty()) m.addSubMenu("Variants Put Away", away_menu(place));
            m.addItem(13, "Roles and Relations...    Ctrl+Alt+K");
            m.addItem(4, "Delete Track");
        }
        const auto guard = juce::Component::SafePointer<Arrangement>(this);
        const auto revision = state.view.revision;
        const auto generation = state.generation;
        m.showMenuAsync({}, [guard, track, clip, revision, generation, anchor](int result) {
            if (!guard || guard->state.generation != generation || guard->state.view.revision != revision) return;
            auto& w = guard->state;
            guard->perform([&] {
                if (result == 1) {
                    w.selection.piano = true;
                    w.publish();
                    if (guard->pianoOpened) guard->pianoOpened();
                } else if (result == 2 || result == 6) {
                    if (const auto view = locate(*w.view.project, clip); view.clip) {
                        const Tick start{view.clip->start.value + view.clip->length.value};
                        const auto ids = result == 2 ? w.commit({DuplicateClip{clip, track, start}})
                                                     : w.commit({DuplicateLinked{clip, track, start}});
                        w.selection.choose(track, {ids.front()}, false);
                        w.publish();
                    }
                } else if (result == 3) w.commit({RemoveClip{clip}});
                else if (result == 4) w.commit({RemoveTrack{track}});
                else if (result == 5 && guard->properties) guard->properties(anchor);
                else if (result == 10) {
                    w.commit({SetTrackParent{track, {}}});
                    guard->reveal(track);
                }
                else if (result == 9) w.commit({SetTrackAudio{track, {}, {}}});
                else if (result == 8 && guard->create_track) guard->create_track(track, anchor.y);
                else if (result == 7) w.commit({MakeUnique{clip}});
                else if (result == 11 && guard->split) guard->split();
                else if (result == 12 && guard->render_audio) guard->render_audio(track, clip.value != 0);
                else if (result == 14) guard->try_variant();
                else if (result == 13 && guard->show_relations) {
                    w.selection.choose(track, {}, false);
                    w.publish();
                    guard->show_relations();
                }
            });
        });
    }
};

} // namespace kj::ui
