#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"
#include "LoopTempoReadout.hpp"

namespace kj::ui {

// A cell is simple only when one matching note starts on the grid and ends
// within it. Any other intersecting material is protected from step edits.
class StepProjection {
public:
    explicit StepProjection(const MidiSource& source) {
        for (const auto& note : source.notes) notes.push_back(&note);
        std::ranges::sort(notes, {}, [](const Note* note) { return note->data.start; });
        std::int64_t end{};
        for (const auto* note : notes) {
            end = std::max(end, note->data.start.value + note->data.duration.value);
            preceding_end.push_back(end);
        }
    }

    struct Cell { const Note* note{}; bool complex{}; };
    Cell at(std::int64_t first, std::int64_t end, unsigned pitch) const {
        const auto start = [](const Note* note) { return note->data.start.value; };
        const auto a = std::ranges::lower_bound(notes, first, {}, start);
        const auto b = std::ranges::lower_bound(notes, end, {}, start);
        const auto index = static_cast<std::size_t>(a - notes.begin());
        if (index && preceding_end[index - 1] > first) return {nullptr, true};
        if (a == b) return {};
        const auto* note = *a;
        if (b - a != 1 || note->data.start.value != first || note->data.pitch != pitch ||
            note->data.duration.value > end - first) return {nullptr, true};
        return {note, false};
    }

private:
    std::vector<const Note*> notes;
    std::vector<std::int64_t> preceding_end;
};

class ChannelRack final : public juce::Component, private juce::ScrollBar::Listener {
public:
    ChannelRack(WorkspaceState& model, Theme& look) : state(model), theme(look) {
        setTitle("Channel Rack step grid");
        setDescription("Use arrow keys to select a step, Space to toggle it, and Enter to open the lane's Piano Roll.");
        setWantsKeyboardFocus(true);
        setMouseClickGrabsKeyboardFocus(true);
        for (auto* control : controls()) addAndMakeVisible(control);
        pitch_label.setText("Pitch", juce::dontSendNotification);
        velocity_label.setText("Velocity", juce::dontSendNotification);
        patterns.setTitle("Select multi-instrument pattern");
        patterns.setTextWhenNothingSelected("Choose Pattern");
        patterns.onChange = [this] {
            const auto index = patterns.getSelectedItemIndex();
            if (index >= 0 && static_cast<std::size_t>(index) < state.view.project->patterns.size())
                select(state.view.project->patterns[static_cast<std::size_t>(index)].id);
        };
        create.onClick = [this] {
            const auto name = "Pattern " + std::to_string(state.view.project->patterns.size() + 1);
            perform([&] { select({state.commit({AddPattern{name, {state.view.project->meters.front().meter.bar_ticks()}}}).front()}); });
        };
        more.onClick = [this] { pattern_menu(); };
        lane_add.onClick = [this] { track_menu(false); };
        lane_actions.onClick = [this] { lane_menu(); };
        roll.onClick = [this] { open_roll(); };
        instrument.onClick = [this] { if (const auto* lane = selected_lane(); lane && edit_instrument) edit_instrument(lane->track); };
        listen.onClick = [this] {
            if (const auto* lane = selected_lane(); lane && audition)
                audition(pitch_value(), velocity_value(), lane->track);
        };
        loop.onClick = [this] { if (loop_pattern) loop_pattern(state.selection.pattern, std::nullopt); };
        tempo.chosen = [this](unsigned milli_bpm) { if (loop_pattern) loop_pattern(state.selection.pattern, milli_bpm); };
        place.onClick = [this] { if (placement_tick) place_at(placement_tick()); };
        pitch.setTitle("Trigger MIDI pitch");
        pitch.setRange(0, 127, 1);
        pitch.setValue(60);
        pitch.onValueChange = [this] {
            if (const auto* lane = selected_lane()) pitches[lane->id] = pitch_value();
            cancel();
            repaint();
        };
        velocity.setTitle("Step velocity");
        velocity.setRange(1, 127, 1);
        velocity.setValue(100);
        apply_velocity.onClick = [this] { change_velocity(); };
        resolution.setTitle("Step grid resolution");
        const char* labels[]{"1/4", "1/8", "1/16", "1/32", "1/8 triplet", "1/16 triplet"};
        for (int i = 0; i < 6; ++i) resolution.addItem(labels[i], i + 1);
        resolution.setSelectedId(3, juce::dontSendNotification);
        resolution.onChange = [this] {
            constexpr std::array<std::int64_t, 6> lengths{960, 480, 240, 120, 320, 160};
            const auto tick = cursor_step * step;
            step = lengths[static_cast<std::size_t>(resolution.getSelectedItemIndex())];
            cursor_step = tick / step;
            range_start.reset();
            follow_cursor();
            cancel();
        };
        for (auto* slider : {&pitch, &velocity}) {
            slider->setSliderStyle(juce::Slider::IncDecButtons);
            slider->setTextBoxStyle(juce::Slider::TextBoxLeft, false, 36, 24);
        }
        horizontal.setTitle("Scroll pattern steps");
        vertical.setTitle("Scroll pattern lanes");
        horizontal.setAutoHide(false);
        vertical.setAutoHide(false);
        horizontal.addListener(this);
        vertical.addListener(this);
    }

    ~ChannelRack() override {
        horizontal.removeListener(this);
        vertical.removeListener(this);
    }

    // A sound that an instrument offers in groups, or a whole group of them.
    struct OfferedSound { const InstrumentProvider* provider; const DeviceOperation* operation; ParameterChoice choice; bool kit; };
    // Adds a track with a lane for each sound, all in one undo step. With a group name they play into a new group.
    void add_sounds(const OfferedSound& from, std::span<const ParameterChoice> sounds, const std::string& group = {});

    std::function<void(const juce::String&)> report;
    std::function<void()> piano_opened;
    std::function<void(TrackId)> edit_instrument;
    std::function<void(unsigned, unsigned, TrackId)> audition;
    std::function<void(const DeviceState&)> hear; // Plays an instrument that is not in the project.
    // Without a tempo the loop starts again. With one, zero for the tempo of the song, it goes on from its place.
    std::function<void(PatternId, std::optional<unsigned>)> loop_pattern;
    std::function<Tick()> placement_tick;

    bool cancel() {
        const auto active = gesture.has_value();
        gesture.reset();
        if (active) repaint();
        return active;
    }

    void refresh() {
        if (generation != state.generation) {
            generation = state.generation;
            pitches.clear();
            first_step = cursor_step = first_row = 0;
        }
        if (gesture && (gesture->generation != generation || gesture->base != state.view.revision ||
                        gesture->pattern != state.selection.pattern || gesture->lane != state.selection.pattern_lane))
            cancel();
        if (indexed != state.view.project) {
            indexed = state.view.project;
            projections.clear();
            patterns.clear(juce::dontSendNotification);
            int item = 0;
            for (const auto& pattern : indexed->patterns) patterns.addItem(juce::String(pattern.name), ++item);
        }
        if (shown != state.selection.pattern) {
            shown = state.selection.pattern;
            first_step = cursor_step = first_row = 0;
            range_start.reset();
        }
        const auto* active = selected_pattern();
        const auto* lane = selected_lane();
        patterns.setSelectedId(active ? static_cast<int>(active - indexed->patterns.data()) + 1 : 0,
                               juce::dontSendNotification);
        for (auto* control : std::array<juce::Component*, 4>{&more, &lane_add, &loop, &place})
            control->setEnabled(active != nullptr);
        for (auto* control : std::array<juce::Component*, 6>{&lane_actions, &roll, &instrument, &listen, &pitch, &apply_velocity})
            control->setEnabled(lane != nullptr);
        if (lane) {
            const auto* source = find_source(*indexed, lane->source);
            const auto [setting, inserted] = pitches.try_emplace(lane->id,
                source && !source->notes.empty() ? source->notes.front().data.pitch : 60u);
            static_cast<void>(inserted);
            pitch.setValue(setting->second, juce::dontSendNotification);
        }
        sync_scroll();
        repaint();
    }

    void show_playhead(PatternId pattern, Tick tick) {
        const auto next = pattern.value != 0 && pattern == state.selection.pattern
            ? std::optional<std::int64_t>(tick.value) : std::nullopt;
        loop.setButtonText(next ? "Restart Loop" : "Loop Pattern");
        if (playhead != next) { playhead = next; repaint(); }
    }

    void show_tempo(const LoopTempo& used, bool looping) { tempo.show(used, looping, selected_pattern() != nullptr); }

    void place_at(Tick target) {
        if (const auto* pattern = selected_pattern()) {
            perform([&] {
                const auto ids = state.commit({PlacePattern{pattern->id, target}});
                state.selection.choose({}, {}, false);
                state.selection.pattern_placement = {ids.front()};
                state.selection.piano = false;
                state.publish();
            });
        }
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(6, 0);
        auto top = bounds.removeFromTop(30);
        auto second = bounds.removeFromTop(30);
        const auto lay = [](juce::Component& component, juce::Rectangle<int>& row, int width) {
            component.setBounds(row.removeFromLeft(width).reduced(2, 1));
        };
        lay(patterns, top, std::clamp(getWidth() - 572, 116, 240));
        lay(create, top, 60); lay(more, top, 78); lay(lane_add, top, 86);
        lay(loop, top, 105); lay(tempo, top, 94); lay(place, top, 118);
        lay(lane_actions, second, 68); lay(roll, second, 86); lay(instrument, second, 90);
        lay(listen, second, 74); lay(resolution, second, 106);
        lay(pitch_label, second, 37); lay(pitch, second, 64);
        lay(velocity_label, second, 58); lay(velocity, second, 64); lay(apply_velocity, second, 99);
        auto base = bounds.removeFromBottom(12);
        horizontal.setBounds(base.withTrimmedLeft(header - 6).withTrimmedRight(12));
        vertical.setBounds(bounds.removeFromRight(12).withTrimmedTop(ruler));
        sync_scroll();
    }

    void paint(juce::Graphics& g) override {
        const auto& p = theme.colors;
        g.fillAll(p.panel);
        g.setColour(p.line);
        g.drawHorizontalLine(0, 0, static_cast<float>(getWidth()));
        const auto* pattern = selected_pattern();
        if (!pattern || pattern->lanes.empty()) {
            text(g, pattern ? "Add a lane from an instrument track." : "Create a pattern to begin.",
                 {14, top_y + 6, getWidth() - 30, 26}, p.muted);
            return;
        }
        text(g, "Lane / Track / Instrument", {12, top_y, header - 18, ruler}, p.muted, 11, true);
        const auto last = std::min(total_steps(), first_step + step_page());
        const auto beat = state.view.project->meters.front().meter.beat_ticks();
        const auto bar_length = state.view.project->meters.front().meter.bar_ticks();
        for (auto i = first_step; i < last; ++i) {
            const auto tick = i * step;
            const auto x = step_x(i);
            const auto label = tick % beat == 0 ? juce::String(tick / bar_length + 1) + "." +
                juce::String(tick % bar_length / beat + 1) : juce::String(i + 1);
            text(g, label, {x, top_y, cell_width, ruler}, p.muted, 10, tick % beat == 0, juce::Justification::centred);
        }
        const auto bottom = std::min(static_cast<int>(pattern->lanes.size()), first_row + row_page());
        for (int row = first_row; row < bottom; ++row) {
            const auto& lane = pattern->lanes[static_cast<std::size_t>(row)];
            const auto track = std::ranges::find(state.view.project->tracks, lane.track, &Track::id);
            const auto active = lane.id == state.selection.pattern_lane;
            const int y = row_y(row);
            g.setColour(active ? p.accent.withAlpha(0.13f) : row % 2 ? p.alternate : p.well);
            g.fillRect(0, y, getWidth() - 18, row_height);
            text(g, juce::String(lane.name), {12, y, header - 18, 17}, p.ink, 12, true);
            if (track != state.view.project->tracks.end())
                text(g, juce::String(track->name) + " / " + juce::String(device_label(state.devices, track->instrument)),
                     {12, y + 16, header - 18, 15}, p.muted, 10);
            const auto& projection = project(lane);
            for (auto i = first_step; i < last; ++i) {
                const auto cell = cell_at(projection, i, lane);
                const auto pending = gesture && gesture->lane == lane.id && gesture->edited.contains(i);
                const auto on = pending ? !gesture->erase : cell.note != nullptr;
                const auto selected_step = active && i >= std::min(cursor_step, range_start.value_or(cursor_step)) &&
                    i <= std::max(cursor_step, range_start.value_or(cursor_step));
                const juce::Rectangle<int> rect{step_x(i) + 2, y + 3, cell_width - 4, row_height - 6};
                g.setColour(on ? p.accent : cell.complex ? p.alternate : p.panel);
                g.fillRoundedRectangle(rect.toFloat(), 3.f);
                g.setColour(selected_step ? p.focus : hovered == std::pair{row, i} ? p.ink : p.line);
                g.drawRoundedRectangle(rect.toFloat().reduced(0.5f), 3.f, selected_step ? 2.f : 1.f);
                if (on || cell.complex) {
                    const auto value = pending ? gesture->velocity : cell.note ? cell.note->data.velocity : 0;
                    text(g, cell.complex ? "+" : juce::String(value), rect, on ? p.well : p.ink,
                         11, true, juce::Justification::centred);
                }
            }
        }
        if (playhead && *playhead / step >= first_step && *playhead / step < last) {
            juce::Graphics::ScopedSaveState guard(g);
            g.setOrigin(0, top_y);
            draw_playhead(g, p, static_cast<float>(step_x(*playhead / step) + cell_width / 2), getHeight() - top_y - 12);
        }
    }

    void mouseMove(const juce::MouseEvent& e) override { hovered = hit(e.x, e.y); repaint(); }
    void mouseExit(const juce::MouseEvent&) override { hovered = {-1, -1}; repaint(); }
    void mouseDown(const juce::MouseEvent& e) override {
        cancel();
        const auto [row, index] = hit(e.x, e.y);
        if (row < 0) return;
        choose_row(row);
        if (e.mods.isPopupMenu()) { lane_menu(); return; }
        if (index < 0) { if (e.getNumberOfClicks() > 1) open_roll(); return; }
        select_step(index, e.mods.isShiftDown());
        if (!e.mods.isShiftDown()) begin(index);
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (!gesture || e.x < header) return;
        const auto target = std::clamp(first_step + (e.x - header) / cell_width, first_step,
                                       std::min(total_steps() - 1, first_step + step_page() - 1));
        const bool forward = target >= gesture->last;
        for (auto i = gesture->last; i != target; ) {
            i += forward ? 1 : -1;
            visit(i);
        }
        gesture->last = target;
        cursor_step = target;
        repaint();
    }
    void mouseUp(const juce::MouseEvent&) override { finish(); }
    void focusLost(FocusChangeType) override { cancel(); }
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override {
        if (e.mods.isShiftDown() || wheel.deltaX != 0.f)
            first_step -= static_cast<std::int64_t>(std::lround((wheel.deltaX != 0.f ? wheel.deltaX : wheel.deltaY) * 16));
        else first_row -= static_cast<int>(std::lround(wheel.deltaY * 8));
        sync_scroll();
        repaint();
    }
    bool keyPressed(const juce::KeyPress& key) override {
        if (key == juce::KeyPress::escapeKey) return cancel();
        const auto* pattern = selected_pattern();
        if (!pattern || pattern->lanes.empty() || key.getModifiers().isCommandDown() || key.getModifiers().isAltDown())
            return false;
        const auto* lane = selected_lane();
        const auto row = lane ? static_cast<int>(lane - pattern->lanes.data()) : 0;
        const auto code = key.getKeyCode();
        if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey) {
            const auto next = std::clamp(row + (code == juce::KeyPress::upKey ? -1 : 1), 0,
                                         static_cast<int>(pattern->lanes.size()) - 1);
            choose_row(next);
            if (next < first_row) first_row = next;
            if (next >= first_row + row_page()) first_row = next - row_page() + 1;
        } else if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) {
            if (!lane) choose_row(row);
            select_step(std::clamp(cursor_step + (code == juce::KeyPress::leftKey ? -1 : 1),
                                  std::int64_t{}, total_steps() - 1), key.getModifiers().isShiftDown());
            follow_cursor();
        } else if (code == juce::KeyPress::spaceKey) {
            if (!lane) choose_row(row);
            begin(cursor_step);
            finish();
        } else if (code == juce::KeyPress::returnKey) {
            if (!lane) choose_row(row);
            open_roll();
        } else return false;
        sync_scroll();
        repaint();
        return true;
    }

private:
    friend class Workspace;
    WorkspaceState& state;
    Theme& theme;
    std::shared_ptr<const Project> indexed;
    std::map<PatternLaneId, unsigned> pitches;
    mutable std::map<SourceId, StepProjection> projections;
    PatternId shown;
    std::uint64_t generation{};
    std::int64_t step{240}, cursor_step{}, first_step{};
    int first_row{};
    std::pair<int, std::int64_t> hovered{-1, -1};
    std::optional<std::int64_t> range_start, playhead;
    struct Gesture {
        std::uint64_t generation;
        Revision base;
        PatternId pattern;
        PatternLaneId lane;
        SourceId source;
        bool erase;
        unsigned pitch, velocity;
        std::int64_t last;
        std::set<std::int64_t> edited{};
        std::vector<Command> commands{};
        bool overflow{};
    };
    std::optional<Gesture> gesture;
    static constexpr int top_y = 60, ruler = 20, header = 197, cell_width = 32, row_height = 33;
    juce::ComboBox patterns, resolution;
    juce::TextButton create{"New"}, more{"Pattern..."}, lane_add{"+ Lane"}, lane_actions{"Lane..."},
        roll{"Piano Roll"}, instrument{"Instrument"}, listen{"Audition"}, loop{"Loop Pattern"},
        place{"Place at Cursor"}, apply_velocity{"Set Velocity"};
    juce::Slider pitch, velocity;
    LoopTempoReadout tempo{theme};
    juce::Label pitch_label, velocity_label;
    juce::ScrollBar horizontal{false}, vertical{true};

    auto controls() -> std::array<juce::Component*, 19> {
        return {&patterns, &resolution, &create, &more, &lane_add, &lane_actions, &roll, &instrument,
                &listen, &loop, &tempo, &place, &apply_velocity, &pitch, &velocity, &pitch_label, &velocity_label,
                &horizontal, &vertical};
    }
    const Pattern* selected_pattern() const { return find_pattern(*state.view.project, state.selection.pattern); }
    const PatternLane* selected_lane() const {
        if (const auto* pattern = selected_pattern()) {
            const auto match = std::ranges::find(pattern->lanes, state.selection.pattern_lane, &PatternLane::id);
            if (match != pattern->lanes.end()) return &*match;
        }
        return nullptr;
    }
    const StepProjection& project(const PatternLane& lane) const {
        return projections.try_emplace(lane.source, *find_source(*state.view.project, lane.source)).first->second;
    }
    unsigned velocity_value() const { return static_cast<unsigned>(velocity.getValue()); }
    unsigned pitch_value() const { return static_cast<unsigned>(pitch.getValue()); }
    StepProjection::Cell cell_at(const StepProjection& projection, std::int64_t index, const PatternLane& lane) const {
        const auto found = pitches.find(lane.id);
        const auto* source = find_source(*state.view.project, lane.source);
        const auto trigger = found != pitches.end() ? found->second
            : source->notes.empty() ? 60u : source->notes.front().data.pitch;
        return projection.at(index * step, std::min((index + 1) * step, source->length.value), trigger);
    }
    std::int64_t total_steps() const { const auto* p = selected_pattern(); return p ? (p->length.value + step - 1) / step : 0; }
    int step_page() const { return std::max(1, (getWidth() - header - 18) / cell_width); }
    int row_page() const { return std::max(1, (getHeight() - top_y - ruler - 12) / row_height); }
    int step_x(std::int64_t index) const { return header + static_cast<int>(index - first_step) * cell_width; }
    int row_y(int row) const { return top_y + ruler + (row - first_row) * row_height; }
    std::pair<int, std::int64_t> hit(int x, int y) const {
        const auto* p = selected_pattern();
        if (!p || y < row_y(first_row) || y >= row_y(first_row + row_page()) ||
            x >= step_x(first_step + step_page())) return {-1, -1};
        const auto row = first_row + (y - row_y(first_row)) / row_height;
        if (row >= static_cast<int>(p->lanes.size())) return {-1, -1};
        const auto i = x >= header ? first_step + (x - header) / cell_width : -1;
        return {row, i < total_steps() ? i : -1};
    }
    void sync_scroll() {
        const auto* active = selected_pattern();
        const auto rows = active ? static_cast<int>(active->lanes.size()) : 0;
        first_row = std::clamp(first_row, 0, std::max(0, rows - row_page()));
        first_step = std::clamp(first_step, std::int64_t{}, std::max<std::int64_t>(0, total_steps() - step_page()));
        cursor_step = std::clamp(cursor_step, std::int64_t{}, std::max<std::int64_t>(0, total_steps() - 1));
        if (range_start && *range_start >= total_steps()) range_start.reset();
        vertical.setRangeLimits(0, std::max(rows, row_page()), juce::dontSendNotification);
        vertical.setCurrentRange(first_row, row_page(), juce::dontSendNotification);
        horizontal.setRangeLimits(0, static_cast<double>(std::max<std::int64_t>(total_steps(), step_page())), juce::dontSendNotification);
        horizontal.setCurrentRange(static_cast<double>(first_step), step_page(), juce::dontSendNotification);
    }
    void scrollBarMoved(juce::ScrollBar* scrollbar, double offset) override {
        if (scrollbar == &vertical) first_row = static_cast<int>(std::lround(offset));
        else first_step = std::llround(offset);
        repaint();
    }
    void follow_cursor() {
        first_step = std::clamp(first_step, std::max<std::int64_t>(0, cursor_step - step_page() + 1), cursor_step);
        sync_scroll();
    }
    void select(PatternId id) {
        state.selection.pattern_placement = {};
        state.selection.pattern = id;
        const auto* pattern = selected_pattern();
        state.selection.pattern_lane = pattern && !pattern->lanes.empty() ? pattern->lanes.front().id : PatternLaneId{};
        if (state.selection.editing_pattern_lane && pattern && !pattern->lanes.empty())
            state.selection.choose_lane(id, pattern->lanes.front());
        state.publish();
    }
    void choose_row(int row) {
        const auto* pattern = selected_pattern();
        const auto& lane = pattern->lanes.at(static_cast<std::size_t>(row));
        if (lane.id != state.selection.pattern_lane) range_start.reset();
        if (state.selection.editing_pattern_lane && lane.id != state.selection.pattern_lane)
            state.selection.choose_lane(pattern->id, lane);
        state.selection.pattern_lane = lane.id;
        state.publish();
    }
    void select_step(std::int64_t index, bool extend) {
        if (extend) { if (!range_start) range_start = cursor_step; }
        else range_start.reset();
        cursor_step = index;
        const auto* lane = selected_lane();
        const auto cell = cell_at(project(*lane), index, *lane);
        if (cell.note) velocity.setValue(cell.note->data.velocity, juce::dontSendNotification);
        repaint();
    }
    void begin(std::int64_t index) {
        if (const auto* lane = selected_lane()) {
            const auto cell = cell_at(project(*lane), index, *lane);
            if (cell.complex) {
                if (report) report("Complex step. Open Piano Roll to edit its notes.");
                return;
            }
            gesture.emplace(Gesture{state.generation, state.view.revision, state.selection.pattern, lane->id,
                                    lane->source, cell.note != nullptr, pitch_value(), velocity_value(), index});
            visit(index);
            repaint();
        }
    }
    void visit(std::int64_t i) {
        auto& pending = *gesture;
        if (pending.overflow || pending.edited.contains(i)) return;
        const auto* lane = selected_lane();
        const auto cell = cell_at(project(*lane), i, *lane);
        if (cell.complex || (cell.note != nullptr) != pending.erase) return;
        if (pending.commands.size() == max_batch) { pending.overflow = true; return; }
        pending.edited.insert(i);
        if (cell.note) pending.commands.emplace_back(RemoveNote{cell.note->id});
        else pending.commands.emplace_back(AddSourceNote{pending.source,
            {{i * step}, {std::min(step, selected_pattern()->length.value - i * step)}, pending.pitch, pending.velocity}});
    }
    void finish() {
        if (!gesture) return;
        auto pending = std::move(*gesture);
        cancel();
        if (pending.generation != state.generation || pending.pattern != state.selection.pattern ||
            pending.lane != state.selection.pattern_lane) return;
        if (pending.overflow) {
            if (report) report("Paint up to 1024 steps per gesture.");
            return;
        }
        perform([&] { state.commit(pending.commands, pending.base); });
    }
    void change_velocity() {
        if (const auto* lane = selected_lane()) {
            const auto other = range_start.value_or(cursor_step);
            const auto first = std::min(other, cursor_step), last = std::max(other, cursor_step);
            if (last - first >= static_cast<std::int64_t>(max_batch)) {
                if (report) report("Select up to 1024 steps for a velocity edit.");
                return;
            }
            std::vector<Command> commands;
            const auto& projection = project(*lane);
            for (auto i = first; i <= last; ++i)
                if (const auto cell = cell_at(projection, i, *lane); cell.note) {
                    auto data = cell.note->data;
                    data.velocity = velocity_value();
                    commands.emplace_back(EditNote{cell.note->id, data});
                }
            perform([&] { state.commit(commands, state.view.revision); });
        }
    }
    void open_roll() {
        if (const auto* lane = selected_lane()) {
            state.selection.choose_lane(state.selection.pattern, *lane);
            state.publish();
            if (piano_opened) piano_opened();
        }
    }
    void pattern_menu();
    void lane_menu();
    void track_menu(bool rebind);
    void choose_kit(const OfferedSound& from);
    void edit_text(juce::String title, juce::String label, juce::String initial,
                   std::function<void(const juce::String&)> submit);
    template<class Action> void perform(Action action) {
        try { action(); } catch (const std::exception& e) { if (report) report(error_text(e)); }
    }
};

} // namespace kj::ui
