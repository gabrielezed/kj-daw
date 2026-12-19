#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include <optional>

namespace kj::ui {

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
        const auto y = row(static_cast<int>(it - tracks.begin()));
        scroll_y += std::min(0, y - lane_top()) + std::max(0, y + lane_height - getHeight());
        viewport_changed();
    }
    std::function<void(Tick)> seek;
    std::function<void(const juce::String&)> report;
    std::function<void()> pianoOpened;
    std::function<void()> rackOpened;
    std::function<void(Tick)> placePattern;
    std::function<void(juce::Point<int>)> properties;
    Timeline timeline;
    std::int64_t snap{ticks_per_quarter / 4};
    Tick playhead{};
    int lane_height{48};
    bool snap_bars{};
    bool conductor{};
    bool draw{};
    bool show_pattern_lane{};
    bool show_arrangement_playhead{true};
    std::int64_t snapped(std::int64_t tick) const {
        return snap_bars ? state.meter().snap_bar({tick}).value : clamp_tick(snap_to(tick, snap));
    }
    void timing_at_playhead(bool tempo);
    bool cancel() {
        const bool in_progress = drag.has_value() || pattern_drag.has_value() || track_drag.has_value();
        track_drag.reset();
        drag.reset();
        pattern_drag.reset();
        repaint();
        return in_progress;
    }
    void viewport_changed() {
        clamp_scroll();
        const auto& tracks = state.view.project->tracks;
        std::size_t visible = 0;
        for (int i = first_visible(); i < static_cast<int>(tracks.size()) && row(i) < getHeight(); ++i) {
            const auto& track = tracks[static_cast<std::size_t>(i)];
            const auto y = row(i) + (lane_height - 24) / 2;
            if (y < lane_top() || y + 24 > getHeight()) continue;
            if (visible == switches.size()) {
                auto& pair = switches.emplace_back(std::make_unique<Switches>());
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
        }
        for (; visible < switches.size(); ++visible) {
            switches[visible]->mute.setVisible(false);
            switches[visible]->solo.setVisible(false);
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
            g.setColour(i % 2 == 0 ? p.well : p.alternate);
            if (y + lane_height <= lane_top()) continue;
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
            text(g, juce::String(i + 1).paddedLeft('0', 2), {10, y + 4, 22, 21}, p.muted, 12, true);
            const int indent = paint_ancestry(g, track.parent, y);
            text(g, track.name, {35 + indent, y + 4, header_width - 95 - indent, 21}, p.ink, 14, true);
            if (lane_height >= 40)
                text(g, track.audio.value && track.clips.empty() ? juce::String("Audio") : juce::String(device_label(state.devices, track.instrument)), {35 + indent, y + 25, header_width - 95 - indent, 17}, p.muted, 12);
            g.setColour(p.line);
            g.drawHorizontalLine(y + lane_height - 1, 0, static_cast<float>(getWidth()));
        }
        {
            juce::Graphics::ScopedSaveState guard(g);
            g.reduceClipRegion(header_width, 0, getWidth() - header_width, getHeight());
            g.setOrigin(header_width, 0);
            draw_grid(g, p, timeline, getWidth() - header_width, getHeight(), state.meter(), snap_bars ? 0 : snap);
            if (conductor) paint_timing(g, p);
            if (pattern_lane()) paint_patterns(g, p);
            g.reduceClipRegion(0, lane_top(), getWidth() - header_width, getHeight() - lane_top());
            for (int i = first_visible(); i < static_cast<int>(tracks.size()) && row(i) < getHeight(); ++i) {
                const auto& track = tracks[static_cast<std::size_t>(i)];
                if (track.audio.value) paint_audio(g, track, row(i));
                for (const auto& clip : track.clips) {
                    const bool dragged = drag && drag->changed && state.selection.clips.contains(clip.id);
                    const bool active = state.selection.clips.contains(clip.id);
                    paint_clip(g, p, track, clip, i, clip.start.value, clip.length.value,
                               active, dragged ? 0.30f : 1.0f);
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
            g.setColour(p.accent);
            if (track_drag->target->value) {
                const auto it = std::ranges::find(tracks, *track_drag->target, &Track::id);
                if (it != tracks.end()) {
                    auto bounds = juce::Rectangle<int>(2, row(static_cast<int>(it - tracks.begin())), header_width - 5, lane_height);
                    bounds = bounds.getIntersection({0, lane_top(), header_width, getHeight() - lane_top()});
                    g.drawRoundedRectangle(bounds.reduced(2).toFloat(), 4.0f, 2.0f);
                }
            } else {
                g.fillRect(0, std::min(getHeight() - 3, row(static_cast<int>(tracks.size()))), header_width, 3);
            }
        }
        if (conductor) {
            text(g, "TEMPO", {12, ruler_height, header_width - 20, timing_height}, p.muted, 11, true);
            text(g, "METER", {12, ruler_height + timing_height, header_width - 20, timing_height}, p.muted, 11, true);
        }
        if (pattern_lane())
            text(g, "PATTERNS", {12, conductor_bottom(), header_width - 20, pattern_height}, p.ink, 11, true);
        {
            juce::Graphics::ScopedSaveState guard(g);
            g.reduceClipRegion(header_width, 0, getWidth() - header_width, getHeight());
            if (show_arrangement_playhead) draw_playhead(g, p, header_width + timeline.x(playhead.value), getHeight());
        }
        g.setColour(hasKeyboardFocus(false) ? p.focus : p.line);
        g.drawVerticalLine(header_width - 1, 0, static_cast<float>(getHeight()));
        g.drawHorizontalLine(getHeight() - 1, 0, static_cast<float>(getWidth()));
    }

    void mouseMove(const juce::MouseEvent& e) override {
        const auto old = hover;
        const auto hit = hit_clip(e.x, e.y);
        hover = hit.clip ? hit.clip->id : ClipId{};
        bool edge = false;
        if (hit.clip && state.uses(hit.clip->source) < 2)
            edge = std::abs(e.x - header_width - timeline.x(hit.clip->start.value + hit.clip->length.value)) < 7;
        setMouseCursor(edge ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
        if (old != hover) repaint();
    }

    void mouseExit(const juce::MouseEvent&) override { hover = {}; repaint(); }

    void mouseDown(const juce::MouseEvent& e) override {
        cancel();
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
            if (seek) seek({snapped(timeline.tick(e.x - header_width))});
            return;
        }
        if (pattern_lane() && e.y >= conductor_bottom() && e.y < lane_top()) {
            pattern_mouse(e);
            return;
        }
        if (e.y < lane_top()) return;
        const int lane = lane_at(e.y);
        const auto& tracks = state.view.project->tracks;
        if (lane < 0 || lane >= static_cast<int>(tracks.size())) return;
        const auto& track = tracks[static_cast<std::size_t>(lane)];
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
        state.selection.choose(track.id, {}, false);
        state.publish();
        if (e.mods.isPopupMenu()) { menu(track.id, {}, e.getPosition()); return; }
        if (e.x < header_width && e.mods.isLeftButtonDown())
            track_drag = TrackDrag{state.view.revision, state.generation, track.id, {}};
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
        if (track_drag) {
            const auto current = *track_drag;
            cancel();
            if (current.target && current.generation == state.generation && current.base == state.view.revision &&
                current.target == track_target(e.getPosition(), current.id)) {
                perform([&] {
                    const std::array<Command, 1> commands{SetTrackParent{current.id, *current.target}};
                    state.commit(commands, current.base);
                    reveal(current.id);
                });
            }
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
        if (e.mods.isCommandDown() || e.mods.isCtrlDown()) timeline.zoom(std::pow(2.0, wheel.deltaY), std::max(0, e.x - header_width));
        else if (e.mods.isShiftDown() || wheel.deltaX != 0.0f) timeline.scroll(-300.0 * (wheel.deltaX != 0.0f ? wheel.deltaX : wheel.deltaY));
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

private:
    WorkspaceState& state;
    Theme& theme;
    struct Switches { TrackId id{}; Revision base{}; juce::TextButton mute{"M"}, solo{"S"}; };
    std::vector<std::unique_ptr<Switches>> switches;
    int scroll_y{};
    ClipId hover;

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
    // The validated hierarchy is bounded. Draw root first so each guide stays in its column.
    int paint_ancestry(juce::Graphics& g, TrackId parent, int y) const {
        if (!parent.value) return 0;
        const auto& tracks = state.view.project->tracks;
        const auto ancestor = std::ranges::find(tracks, parent, &Track::id);
        if (ancestor == tracks.end()) return 0;
        const auto offset = paint_ancestry(g, ancestor->parent, y);
        g.setColour(track_colour(parent.value));
        g.fillRect(33 + offset, y, 2, lane_height - 1);
        return offset + 8;
    }

    struct TrackDrag {
        Revision base;
        std::uint64_t generation;
        TrackId id;
        std::optional<TrackId> target;
    };
    std::optional<TrackDrag> track_drag;
    std::optional<TrackId> track_target(juce::Point<int> point, TrackId source) const {
        if (!getLocalBounds().contains(point) || point.x >= header_width ||
            (point.y >= ruler_height && point.y < lane_top())) return {};
        const auto& tracks = state.view.project->tracks;
        const auto index = static_cast<std::size_t>(lane_at(point.y));
        const auto target = point.y < ruler_height || index >= tracks.size() ? TrackId{} : tracks[index].id;
        const auto from = std::ranges::find(tracks, source, &Track::id);
        if (from == tracks.end() || from->parent == target) return {};
        for (auto id = target; id.value;) {
            if (id == source) return {};
            id = std::ranges::find(tracks, id, &Track::id)->parent;
        }
        return target;
    }
    std::optional<Drag> drag;
    struct PatternDrag {
        Revision base;
        std::uint64_t generation;
        PatternPlacementId id;
        Tick start, length, target;
        int x;
    };
    std::optional<PatternDrag> pattern_drag;

    static constexpr int timing_height = 22;
    static constexpr int pattern_height = 34;
    bool pattern_lane() const { return show_pattern_lane || !state.view.project->pattern_placements.empty(); }
    int conductor_bottom() const { return ruler_height + (conductor ? 2 * timing_height : 0); }
    int lane_top() const { return conductor_bottom() + (pattern_lane() ? pattern_height : 0); }
    int row(int index) const { return lane_top() + index * lane_height - scroll_y; }
    int first_visible() const { return scroll_y / lane_height; }
    int lane_at(int y) const { return (std::max(y, lane_top()) - lane_top() + scroll_y) / lane_height; }
    void clamp_scroll() {
        const auto height = static_cast<int>(state.view.project->tracks.size()) * lane_height;
        scroll_y = std::clamp(scroll_y, 0, std::max(0, height - getHeight() + lane_top() + lane_height));
    }
    static std::int64_t clamp_tick(std::int64_t tick) { return std::clamp(tick, std::int64_t{}, max_tick); }

    ClipView hit_clip(int x, int y) const {
        if (x < header_width || y < lane_top()) return {};
        const auto& tracks = state.view.project->tracks;
        const auto index = lane_at(y);
        if (index >= static_cast<int>(tracks.size())) return {};
        const auto& track = tracks[static_cast<std::size_t>(index)];
        for (auto it = track.clips.rbegin(); it != track.clips.rend(); ++it) {
            const auto left = header_width + timeline.x(it->start.value);
            const auto right = std::max(left + 3, header_width + timeline.x(it->start.value + it->length.value));
            if (x >= left && x <= right) return {&track, &*it, find_source(*state.view.project, it->source)};
        }
        return {};
    }

    void paint_timing(juce::Graphics&, const Palette&) const;
    void paint_patterns(juce::Graphics&, const Palette&) const;
    void pattern_mouse(const juce::MouseEvent&);
    void timing_mouse(const juce::MouseEvent&);
    void timing_menu(bool tempo, Tick, std::uint64_t id, juce::Point<int> screen);
    void timing_dialog(bool tempo, Tick, std::uint64_t id, Revision, std::uint64_t generation);

    void paint_audio(juce::Graphics& g, const Track& track, int y) const {
        const auto* asset = find_asset(*state.view.project, track.audio);
        if (!asset) return;
        const auto& p = theme.colors;
        const auto& clock = state.elapsed();
        const auto start = clock.frame(track.audio_start).value;
        const auto& meta = asset->metadata;
        const auto at = [&](std::size_t bin) {
            const auto time = start + (meta.frames * 1000 * bin) / (meta.rate * asset_waveform_bins);
            return timeline.x(clock.tick({time}).value);
        };
        const auto left = timeline.x(track.audio_start.value);
        const auto right = std::max(left + 3, at(asset_waveform_bins));
        const auto tint = track_colour(track.id.value);
        juce::Graphics::ScopedSaveState save(g);
        const juce::Rectangle<float> box{left, static_cast<float>(y + 2), right - left, static_cast<float>(lane_height - 4)};
        g.reduceClipRegion(box.getSmallestIntegerContainer());
        g.setColour(p.panel.interpolatedWith(tint, 0.32f));
        g.fillRect(box);
        if (right - left > 36) text(g, asset->content ? juce::String(asset->name) : "Missing audio", {static_cast<int>(left) + 5, y + 2, 300, 15},
             asset->content ? p.ink : p.danger, 12, true);
        if (!asset->content) return;
        const auto bins = asset->content->waveform();
        const auto half = static_cast<float>(lane_height - 21) * 0.5f;
        g.setColour(tint.interpolatedWith(p.ink, 0.58f));
        for (std::size_t i = 0; i < bins.size(); ++i) {
            const auto x = at(i);
            g.fillRect(x, static_cast<float>(y + 18) + half * (1 - bins[i].high),
                       std::max(1.0f, at(i + 1) - x), std::max(1.0f, half * (bins[i].high - bins[i].low)));
        }
    }

    void paint_clip(juce::Graphics& g, const Palette& p, const Track& track, const MidiClip& clip,
                    int lane, std::int64_t start, std::int64_t length, bool active, float opacity) const {
        const auto x = timeline.x(start);
        const auto right = timeline.x(start + length);
        if (right < 0 || x >= getWidth() - header_width) return;
        const auto y = static_cast<float>(row(lane) + 2);
        const auto h = static_cast<float>(lane_height - 4);
        const auto width = std::max(3.0f, right - x);
        const auto tint = track_colour(track.id.value);
        const juce::Rectangle<float> box{x + 1, y, width - 2, h};
        g.setColour(p.well.interpolatedWith(tint, active ? 0.40f : hover == clip.id ? 0.31f : 0.24f).withAlpha(opacity));
        g.fillRect(box);
        g.setColour(tint.withAlpha(0.34f * opacity));
        g.fillRect(box.withHeight(18.0f));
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

    template<class Action> void perform(Action action) {
        try { action(); } catch (const std::exception& e) { if (report) report(e.what()); }
    }

    void menu(TrackId track, ClipId clip, juce::Point<int> anchor) {
        juce::PopupMenu m;
        if (clip.value != 0) {
            m.addItem(1, "Open Piano Roll");
            m.addItem(5, "Clip Properties...");
            m.addItem(2, "Duplicate Independently");
            m.addItem(6, "Duplicate Linked");
            m.addItem(7, "Make Unique");
            m.addItem(3, "Delete Clip");
        } else {
            m.addItem(8, "Add Subtrack...");
            const auto& tracks = state.view.project->tracks;
            const auto item = std::ranges::find(tracks, track, &Track::id);
            if (item != tracks.end() && item->parent.value) m.addItem(10, "Move to Top Level");
            if (item != tracks.end() && item->audio.value) m.addItem(9, "Remove Audio from Track");
            m.addItem(5, "Track Properties...");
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
            });
        });
    }
};

} // namespace kj::ui
