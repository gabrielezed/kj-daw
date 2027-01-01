#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"
#include "ControlLaneEditor.hpp"
#include "KeyCheck.hpp"
#include <map>
#include <optional>

namespace kj::ui {

class PianoRoll final : public juce::Component, public juce::SettableTooltipClient {
public:
    PianoRoll(WorkspaceState& model, Theme& appearance) : controls(model), state(model), theme(appearance) {
        setTitle("Piano roll, velocity and MIDI control editor");
        setDescription("Click the grid to create a note, or the keys to audition a pitch. Drag notes or their right edges. "
                       "Shift-drag to select in a rectangle. Click the name of the strip below the notes to edit velocity, "
                       "pitch bend or a controller there. In instrument mode (Ctrl+K) the computer keyboard plays notes: "
                       "Z to / is the lower octave, Q to P the upper one, Page Up and Page Down change octave. "
                       "Ctrl+E toggles step input.");
        setWantsKeyboardFocus(true);
        setMouseClickGrabsKeyboardFocus(true);
    }

    std::function<void(Tick)> seek;
    std::function<void(unsigned, unsigned)> live_key;
    std::function<void(unsigned, unsigned)> audition;
    std::function<void(juce::Point<int>)> properties;
    std::function<void(const juce::String&)> report;
    // Called when the typing keyboard, recording or octave state changes, so the toolbar can follow.
    std::function<void()> modes_changed;
    Timeline timeline{0, 94, 18};
    Tick playhead{};
    bool arrangement_context{true};
    std::optional<Tick> pattern_playhead;
    // The drawn play cursor in this editor's source-relative ticks, the anchor for zooming. Without one, the start.
    std::int64_t cursor_tick() const {
        const auto v = state.selection.editing(*state.view.project);
        if (v.clip && v.source && arrangement_context)
            return std::clamp<std::int64_t>(playhead.value - v.clip->start.value, 0, v.source->length.value);
        if (state.selection.editing_pattern_lane && pattern_playhead) return pattern_playhead->value;
        return 0;
    }
    void zoom_at_cursor(double factor) {
        timeline.zoom_at_tick(factor, cursor_tick(), std::max(1, getWidth() - keyboard_width));
        repaint();
    }
    std::int64_t snap{ticks_per_quarter / 4};
    KeyCheckState key_check;
    ControlLaneEditor controls;

    // Shows velocities, or one MIDI control, below the notes.
    void show_control(std::optional<unsigned> control) {
        cancel();
        controls.control = control;
        repaint();
    }

    void changed_clip() {
        const auto v = state.selection.editing(*state.view.project);
        const auto source = v.source ? v.source->id : SourceId{};
        if (shown_clip == state.selection.clip && shown_source == source && shown_generation == state.generation) return;
        shown_clip = state.selection.clip;
        shown_source = source;
        shown_generation = state.generation;
        cancel();
        release_all_keys(false);
        step_cursor = 0;
        timeline.offset = 0;
        int middle = 64;
        int highest = 64;
        if (v.source && !v.source->notes.empty()) {
            const auto pitch_of = [](const Note& n) { return n.data.pitch; };
            const auto [low, high] = std::ranges::minmax_element(v.source->notes, {}, pitch_of);
            middle = static_cast<int>((low->data.pitch + high->data.pitch) / 2);
            highest = static_cast<int>(high->data.pitch);
        }
        top_pitch = std::clamp(std::max(highest + 1, middle + visible_rows() / 2), 0, 127);
    }

    bool cancel() {
        const auto result = gesture.has_value() || controls.dragging() || audition_key >= 0;
        audition_key = -1;
        controls.cancel();
        gesture.reset();
        repaint();
        return result;
    }

    void paint(juce::Graphics& g) override {
        const auto& p = theme.colors;
        const auto v = state.selection.editing(*state.view.project);
        g.fillAll(p.well);
        g.setColour(p.panel);
        g.fillRect(0, 0, getWidth(), ruler_height);
        g.fillRect(0, 0, keyboard_width, getHeight());
        if (!v.source) {
            text(g, "Select a MIDI clip or pattern to edit its notes", {14, 42, getWidth() - 28, 22}, p.muted);
            return;
        }
        text(g, typing_keyboard ? "KEYS " + pitch_name(keyboard_base) : juce::String("PITCH"),
             {11, 0, keyboard_width - 12, ruler_height}, typing_keyboard ? p.accent : p.muted, 11, true);
        {
            juce::Graphics::ScopedSaveState guard(g);
            g.reduceClipRegion(0, ruler_height, getWidth(), notes_bottom() - ruler_height);
            for (int pitch = top_pitch; pitch >= 0 && y(pitch) < notes_bottom(); --pitch) {
                const auto top = y(pitch);
                const auto black = black_key(pitch);
                g.setColour(black ? p.alternate : p.well);
                g.fillRect(0, top, getWidth(), pitch_height);
                if (black) {
                    g.setColour(p.muted.interpolatedWith(p.backdrop, 0.30f));
                    g.fillRect(0, top + 1, keyboard_width - 30, pitch_height - 2);
                }
                if (audition_key == pitch || sounding(pitch)) {
                    g.setColour(p.accent.withAlpha(0.35f));
                    g.fillRect(0, top, keyboard_width, pitch_height);
                }
                g.setColour(pitch % 12 == 0 ? p.line : p.grid);
                g.drawHorizontalLine(top + pitch_height - 1, 0, static_cast<float>(getWidth()));
                if (!black || pitch_height >= 20)
                    text(g, pitch_name(pitch), {keyboard_width - 31, top, 30, pitch_height}, p.muted, 11, pitch % 12 == 0);
            }
        }
        g.setColour(p.panel);
        g.fillRect(0, notes_bottom(), getWidth(), velocity_height);
        draw_strip_header(g, p, *v.source);

        const auto end = timeline.x(v.source->length.value);
        {
            juce::Graphics::ScopedSaveState guard(g);
            g.reduceClipRegion(keyboard_width, 0, getWidth() - keyboard_width, getHeight());
            g.setOrigin(keyboard_width, 0);
            const auto length = getWidth() - keyboard_width;
            const auto outside = std::clamp(static_cast<int>(end), 0, length);
            g.setColour(p.backdrop.withAlpha(0.7f));
            g.fillRect(outside, ruler_height, length - outside, getHeight() - ruler_height);
            if (state.selection.editing_pattern_lane)
                draw_grid(g, p, timeline, length, getHeight(), state.pattern_meter(), snap, v.source->length.value);
            else draw_grid(g, p, timeline, length, getHeight(), v.source->length.value, snap);
            g.setColour(p.line);
            g.drawHorizontalLine(notes_bottom(), 0, static_cast<float>(length));
            g.drawVerticalLine(static_cast<int>(end), 0, static_cast<float>(getHeight()));
            if (controls.control) {
                juce::Graphics::ScopedSaveState strip_guard(g);
                g.reduceClipRegion(strip());
                controls.paint(g, p, *v.source, timeline, strip());
            } else for (std::size_t index = 0; index < v.source->notes.size(); ++index) {
                const auto& note = v.source->notes[index];
                draw_velocity(g, p, note, state.selection.notes.contains(note.id),
                              handle_offset(index));
            }
            {
                juce::Graphics::ScopedSaveState note_guard(g);
                g.reduceClipRegion(0, ruler_height, length, notes_bottom() - ruler_height);
                for (const auto& note : v.source->notes) {
                    const auto selected = state.selection.notes.contains(note.id);
                    draw_note(g, p, note.data, selected, selected && moving() ? 0.30f : 1.0f);
                }
                if (gesture) {
                    if (gesture->mode == Mode::box) {
                        auto box = drag_box().translated(-keyboard_width, 0);
                        g.setColour(p.accent.withAlpha(0.16f));
                        g.fillRect(box);
                        g.setColour(p.accent);
                        g.drawRect(box);
                    } else if (gesture->mode == Mode::create) {
                        draw_note(g, p, gesture->created, true, 0.85f);
                    } else {
                        for (const auto& item : gesture->notes) draw_note(g, p, adjusted(item), true, 0.85f);
                    }
                }
            }
            if (gesture && gesture->mode == Mode::velocity && !gesture->notes.empty()) {
                for (const auto& item : gesture->notes) {
                    auto updated = item;
                    updated.data = adjusted(item);
                    draw_velocity(g, p, updated, true, 0);
                }
                const auto value = adjusted(gesture->notes.front()).velocity;
                const int x = std::clamp(gesture->point.x - keyboard_width + 9, 2, std::max(2, length - 48));
                g.setColour(p.panel);
                g.fillRoundedRectangle(static_cast<float>(x), static_cast<float>(notes_bottom() + 4), 40.0f, 19.0f, 3.0f);
                text(g, juce::String(value), {x + 5, notes_bottom() + 4, 38, 19}, p.accent, 12, true);
            }
            if (recording && step_cursor <= v.source->length.value) {
                const auto x = timeline.x(step_cursor);
                g.setColour(p.danger.withAlpha(0.9f));
                g.fillRect(x, static_cast<float>(ruler_height), 1.5f, static_cast<float>(notes_bottom() - ruler_height));
                juce::Path marker;
                marker.addTriangle(x - 5, static_cast<float>(ruler_height - 8), x + 6, static_cast<float>(ruler_height - 8),
                                   x, static_cast<float>(ruler_height - 1));
                g.fillPath(marker);
            }
            if (v.clip && arrangement_context) {
                const auto relative = playhead.value - v.clip->start.value;
                if (relative >= 0 && relative <= v.source->length.value)
                    draw_playhead(g, p, timeline.x(relative), getHeight());
            } else if (state.selection.editing_pattern_lane && pattern_playhead)
                draw_playhead(g, p, timeline.x(pattern_playhead->value), getHeight());
        }
        g.setColour(hasKeyboardFocus(false) ? p.focus : p.line);
        g.drawVerticalLine(keyboard_width - 1, 0, static_cast<float>(getHeight()));
        g.drawHorizontalLine(notes_bottom(), 0, static_cast<float>(getWidth()));
    }

    void mouseDown(const juce::MouseEvent& e) override {
        cancel();
        const auto v = state.selection.editing(*state.view.project);
        if (!v.source) return;
        if (e.x < keyboard_width) {
            if (e.y >= notes_bottom()) strip_menu();
            else if (!e.mods.isPopupMenu() && e.y >= ruler_height) play_key_at(e.y);
            return;
        }
        const auto& clip = *v.source;
        const auto tick = timeline.tick(e.x - keyboard_width);
        if (e.y < ruler_height) {
            step_cursor = std::clamp(snap_to(tick, snap), std::int64_t{}, std::max<std::int64_t>(0, clip.length.value - 1));
            repaint();
            if (seek && v.clip) seek({v.clip->start.value + std::clamp(snap_to(tick, snap), std::int64_t{}, clip.length.value)});
            return;
        }
        state.selection.piano = true;
        if (controls.control && e.y >= notes_bottom()) {
            if (e.mods.isPopupMenu()) strip_menu();
            else guarded([&] { controls.press(e, in_grid(e), clip, timeline, snap, strip()); });
            repaint();
            return;
        }
        const auto* hit = e.y >= notes_bottom() ? velocity_hit(e.getPosition(), clip) : note_hit(e.getPosition(), clip);
        if (e.mods.isPopupMenu()) {
            if (hit && !state.selection.notes.contains(hit->id)) {
                state.selection.notes = {hit->id};
                state.publish();
            }
            if (hit) note_menu(e.getPosition());
            return;
        }
        if (hit && e.mods.isAltDown() && e.y < notes_bottom()) {
            cycle_note(e.getPosition(), clip);
            return;
        }
        const bool toggle = e.mods.isShiftDown() || e.mods.isCommandDown();
        Gesture next{Mode::box, state.view.revision, state.generation, clip.id,
                     e.getPosition(), e.getPosition(), {}, {}, 0, 0, 0, false, toggle};
        if (hit) {
            if (toggle && e.y < notes_bottom()) {
                if (!state.selection.notes.erase(hit->id)) state.selection.notes.insert(hit->id);
                state.publish();
                return;
            }
            if (!state.selection.notes.contains(hit->id)) state.selection.notes = {hit->id};
            if (e.y >= notes_bottom()) next.mode = Mode::velocity;
            else next.mode = resize_edge(*hit, e.x)
                           ? Mode::resize : Mode::move;
            next.anchor = next.mode == Mode::resize ? hit->data.start.value + hit->data.duration.value
                                                   : hit->data.start.value;
            for (const auto& note : clip.notes)
                if (state.selection.notes.contains(note.id)) next.notes.push_back(note);
            if (next.mode != Mode::velocity && audition) audition(hit->data.pitch, hit->data.velocity);
            next.grabbed = next.heard = hit->data.pitch;
        } else if (e.y < notes_bottom() && !toggle) {
            if (timeline.tick_at(e.x - keyboard_width) >= static_cast<double>(clip.length.value)) return;
            const auto last_tick = clip.length.value - 1;
            const auto last_start = snap > 0 ? last_tick / snap * snap : last_tick;
            const auto start = std::clamp(snap_to(tick, snap), std::int64_t{}, last_start);
            next.mode = Mode::create;
            next.created = {{start}, {std::min(last_duration, clip.length.value - start)},
                            static_cast<unsigned>(pitch_at(e.y)), velocity};
            next.changed = true;
        } else if (e.y >= notes_bottom()) {
            return;
        } else if (!toggle) {
            state.selection.notes.clear();
        }
        gesture = std::move(next);
        state.publish();
    }

    void mouseDrag(const juce::MouseEvent& e) override {
        if (audition_key >= 0) {
            if (e.x < keyboard_width && e.y >= ruler_height && e.y < notes_bottom()) play_key_at(e.y);
            return;
        }
        if (controls.dragging()) {
            const auto v = state.selection.editing(*state.view.project);
            if (v.source) controls.move(e, in_grid(e), *v.source, timeline, snap, strip());
            else controls.cancel();
            repaint();
            return;
        }
        if (!gesture || gesture->generation != state.generation || gesture->base != state.view.revision) return;
        auto& d = *gesture;
        const auto* source = find_source(*state.view.project, d.source);
        if (!source) return;
        d.point = e.getPosition();
        const auto& clip = *source;
        if (d.mode == Mode::box) {
            d.changed = e.getDistanceFromDragStart() > 2;
        } else if (d.mode == Mode::create) {
            const auto end = snap_to(timeline.tick(e.x - keyboard_width), snap);
            if (e.getDistanceFromDragStart() > 3)
                d.created.duration.value = std::clamp(end - d.created.start.value, std::int64_t{1},
                                                     clip.length.value - d.created.start.value);
        } else if (d.mode == Mode::velocity) {
            d.velocity_delta = static_cast<int>(std::lround((d.origin.y - e.y) * 127.0 / (velocity_height - 12)));
            d.changed = d.velocity_delta != 0;
        } else {
            const auto delta = static_cast<std::int64_t>(std::llround((e.x - d.origin.x) / timeline.pixels_per_tick()));
            d.delta = delta == 0 ? 0 : d.mode == Mode::move ? snap_to(delta, snap)
                                                            : snap_to(d.anchor + delta, snap) - d.anchor;
            d.pitch_delta = d.mode == Mode::move ? pitch_at(e.y) - pitch_at(d.origin.y) : 0;
            for (const auto& item : d.notes) {
                const auto& n = item.data;
                const auto remaining = clip.length.value - n.start.value - n.duration.value;
                d.delta = std::clamp(d.delta, d.mode == Mode::move ? -n.start.value : 1 - n.duration.value, remaining);
                d.pitch_delta = std::clamp(d.pitch_delta, -static_cast<int>(n.pitch), 127 - static_cast<int>(n.pitch));
            }
            d.changed = d.delta != 0 || d.pitch_delta != 0;
            // Like FL Studio, a note dragged to another pitch sounds the new pitch once.
            const auto heard = static_cast<unsigned>(static_cast<int>(d.grabbed) + d.pitch_delta);
            if (d.mode == Mode::move && heard != d.heard) {
                d.heard = heard;
                if (audition) audition(heard, d.notes.empty() ? velocity : d.notes.front().data.velocity);
            }
        }
        repaint();
    }

    void mouseUp(const juce::MouseEvent&) override {
        if (controls.dragging()) {
            guarded([&] { controls.release(); });
            repaint();
            return;
        }
        if (!gesture) {
            cancel();
            return;
        }
        const auto& d = *gesture;
        if (d.generation != state.generation || d.base != state.view.revision) {
            cancel();
            return;
        }
        if (!d.changed) { cancel(); return; }
        try {
            if (d.mode == Mode::box) {
                if (const auto* source = find_source(*state.view.project, d.source)) {
                    for (const auto& note : source->notes) {
                        if (drag_box().intersects(note_box(note.data).translated(keyboard_width, 0).getSmallestIntegerContainer()))
                            state.selection.notes.insert(note.id);
                    }
                }
                state.publish();
            } else if (d.mode == Mode::create) {
                const auto created = d.created;
                const std::array<Command, 1> commands{AddSourceNote{d.source, created}};
                const auto ids = state.commit(commands, d.base);
                state.selection.notes = {{ids.front()}};
                last_duration = created.duration.value;
                if (audition) audition(created.pitch, created.velocity);
                state.publish();
            } else if (d.mode == Mode::move) {
                std::vector<NoteId> ids;
                ids.reserve(d.notes.size());
                for (const auto& note : d.notes) ids.push_back(note.id);
                const std::array<Command, 1> commands{MoveSourceNotes{d.source, {d.delta}, d.pitch_delta, std::move(ids)}};
                state.commit(commands, d.base);
            } else {
                std::vector<Command> commands;
                const auto new_velocity = adjusted(d.notes.front()).velocity;
                for (const auto& item : d.notes) {
                    const auto next = adjusted(item);
                    if (item.data != next) commands.emplace_back(EditNote{item.id, next});
                }
                if (d.mode == Mode::velocity) velocity = new_velocity;
                state.commit(commands, d.base);
            }
        } catch (const std::exception& e) {
            if (report) report(error_text(e));
        }
        cancel();
    }

    void mouseMove(const juce::MouseEvent& e) override {
        const auto v = state.selection.editing(*state.view.project);
        const auto* hit = v.source && e.y < notes_bottom() ? note_hit(e.getPosition(), *v.source) : nullptr;
        const auto edge = hit && resize_edge(*hit, e.x);
        setMouseCursor(edge ? juce::MouseCursor::LeftRightResizeCursor
            : v.source && !hit && e.x >= keyboard_width && e.y >= ruler_height && e.y < notes_bottom() &&
              timeline.tick_at(e.x - keyboard_width) < static_cast<double>(v.source->length.value) ? juce::MouseCursor::CrosshairCursor
            : juce::MouseCursor::NormalCursor);
        if (hit && key_check.active()) setTooltip(key_check.tooltip_for_note(hit->data.pitch));
        else setTooltip({});
    }

    void mouseExit(const juce::MouseEvent&) override { setTooltip({}); }

    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override {
        if (e.mods.isAltDown()) {
            const auto anchor = pitch_at(e.y);
            pitch_height = std::clamp(pitch_height + static_cast<int>(std::lround(wheel.deltaY * 7)), 9, 32);
            top_pitch = std::clamp(anchor + (e.y - ruler_height) / pitch_height, 0, 127);
        } else if (e.mods.isCommandDown() || e.mods.isCtrlDown()) {
            zoom_at_cursor(std::pow(2.0, std::clamp(static_cast<double>(wheel.deltaY) * 3.0, -2.0, 2.0)));
        } else if (e.mods.isShiftDown() || wheel.deltaX != 0.0f) {
            timeline.scroll(-300.0 * (wheel.deltaX != 0.0f ? wheel.deltaX : wheel.deltaY));
        } else {
            top_pitch = std::clamp(top_pitch + static_cast<int>(std::lround(wheel.deltaY * 12)),
                                   std::min(127, visible_rows() - 1), 127);
        }
        repaint();
    }

    bool keyPressed(const juce::KeyPress& key) override {
        if (typing_key(key)) return true;
        if (key == juce::KeyPress::escapeKey) {
            if (cancel()) return true;
            if (!state.selection.notes.empty()) {
                state.selection.notes.clear();
                state.publish();
                return true;
            }
        }
        return false;
    }

    // Ends the notes whose keys are up. The workspace calls it, because the keys play wherever the focus is.
    void release_lifted_keys() {
        std::vector<int> released;
        for (const auto& item : held_keys)
            if (!juce::KeyPress::isKeyCurrentlyDown(item.first)) released.push_back(item.first);
        for (const auto code : released) release_key(code);
    }

    // The computer keyboard as a piano, as in FL Studio. Z S X D C V G B H N J M , L . ; / play the lower octave
    // from the keyboard base, Q 2 W 3 E R 5 T 6 Y 7 U I 9 O 0 P the octave above it.
    static int typing_offset(int code) {
        // Delete, F2 and the arrows have codes above the characters. On Windows a wchar_t would cut them down to one.
        if (code < 0 || code > 127) return -1;
        switch (juce::CharacterFunctions::toUpperCase(static_cast<juce::juce_wchar>(code))) {
            case 'Z': return 0;  case 'S': return 1;  case 'X': return 2;  case 'D': return 3;  case 'C': return 4;
            case 'V': return 5;  case 'G': return 6;  case 'B': return 7;  case 'H': return 8;  case 'N': return 9;
            case 'J': return 10; case 'M': return 11; case ',': return 12; case 'L': return 13; case '.': return 14;
            case ';': return 15; case '/': return 16;
            case 'Q': return 12; case '2': return 13; case 'W': return 14; case '3': return 15; case 'E': return 16;
            case 'R': return 17; case '5': return 18; case 'T': return 19; case '6': return 20; case 'Y': return 21;
            case '7': return 22; case 'U': return 23; case 'I': return 24; case '9': return 25; case 'O': return 26;
            case '0': return 27; case 'P': return 28;
            default: return -1;
        }
    }

    bool typing_keyboard{}; // Instrument mode, for the whole window.
    bool recording{false};
    int keyboard_base{48};
    std::int64_t step_cursor{};

    void set_typing_keyboard(bool enabled) {
        if (typing_keyboard == enabled) return;
        if (!enabled) release_all_keys(true);
        typing_keyboard = enabled;
        changed_modes();
    }

    void set_recording(bool enabled) {
        if (recording == enabled) return;
        release_all_keys(true);
        recording = enabled;
        if (recording) {
            const auto v = state.selection.editing(*state.view.project);
            const auto length = v.source ? v.source->length.value : 0;
            step_cursor = std::clamp(snap > 0 ? cursor_tick() / snap * snap : cursor_tick(), std::int64_t{},
                                     std::max<std::int64_t>(0, length - 1));
            if (!typing_keyboard) typing_keyboard = true;
        }
        changed_modes();
    }

    void shift_octave(int octaves) {
        const auto base = std::clamp(keyboard_base + 12 * octaves, 0, 96);
        if (base == keyboard_base) return;
        release_all_keys(true);
        keyboard_base = base;
        reveal(keyboard_base);
        reveal(std::min(127, keyboard_base + 28));
        changed_modes();
    }

    // Presses one computer key as a piano key. Returns false when the key is not part of the typing keyboard.
    bool press_key(int code) {
        const auto offset = typing_offset(code);
        if (offset < 0) return false;
        code = static_cast<int>(juce::CharacterFunctions::toUpperCase(static_cast<juce::juce_wchar>(code)));
        if (held_keys.contains(code)) return true; // keyboard auto-repeat
        const auto v = state.selection.editing(*state.view.project);
        const auto pitch = keyboard_base + offset;
        if (pitch > 127) {
            if (report) report("Key above the MIDI range. Lower the octave.");
            return true;
        }
        Held held{static_cast<unsigned>(pitch)};
        if (live_key) live_key(held.pitch, velocity);
        if (recording && (!v.source || !isVisible())) {
            if (report) report("Not recorded. Open a clip in the Piano Roll to enter steps.");
        } else if (recording) {
            const auto now = juce::Time::getMillisecondCounterHiRes();
            if (step_chord && now - chord_start > 75.0) {
                step_cursor += step_length();
                step_chord = false;
            }
            if (!step_chord) chord_start = now;
            if (step_insert(*v.source, held.pitch)) step_chord = true;
        }
        held_keys[code] = held;
        reveal(pitch);
        repaint();
        return true;
    }

    // Releases one computer key. The audio thread times live notes. Step input advances after the last key of a chord.
    void release_key(int code) {
        code = static_cast<int>(juce::CharacterFunctions::toUpperCase(static_cast<juce::juce_wchar>(code)));
        const auto found = held_keys.find(code);
        if (found == held_keys.end()) return;
        const auto held = found->second;
        if (live_key) live_key(held.pitch, 0);
        held_keys.erase(found);
        if (held_keys.empty() && step_chord) {
            step_chord = false;
            step_cursor += step_length();
        }
        repaint();
    }

private:
    friend class Workspace;
    WorkspaceState& state;
    Theme& theme;
    ClipId shown_clip;
    SourceId shown_source;
    std::uint64_t shown_generation{};
    int top_pitch{75};
    int pitch_height{12};
    int audition_key{-1};
    unsigned velocity{96};
    std::int64_t last_duration{ticks_per_quarter / 2};
    enum class Mode { box, move, resize, velocity, create };
    struct Gesture {
        Mode mode;
        Revision base;
        std::uint64_t generation;
        SourceId source;
        juce::Point<int> origin, point;
        std::vector<Note> notes;
        NoteData created;
        std::int64_t delta;
        int pitch_delta, velocity_delta;
        bool changed, additive;
        std::int64_t anchor{};
        unsigned grabbed{}, heard{};
    };
    std::optional<Gesture> gesture;
    struct Held {
        unsigned pitch{};
    };
    std::map<int, Held> held_keys;
    bool step_chord{};
    double chord_start{};

    bool sounding(int pitch) const {
        return std::ranges::any_of(held_keys, [pitch](const auto& item) { return static_cast<int>(item.second.pitch) == pitch; });
    }

    void changed_modes() {
        repaint();
        if (modes_changed) modes_changed();
    }

    bool typing_key(const juce::KeyPress& key) {
        if (!typing_keyboard) return false;
        const auto mods = key.getModifiers();
        if (mods.isCommandDown() || mods.isCtrlDown() || mods.isAltDown()) return false;
        const auto code = key.getKeyCode();
        if (code == juce::KeyPress::pageUpKey || code == juce::KeyPress::pageDownKey) {
            shift_octave(code == juce::KeyPress::pageUpKey ? 1 : -1);
            return true;
        }
        // A letter or digit between the notes, such as A, must not change the project or the layout either.
        return press_key(code) || (code >= 0 && code < 128 && juce::CharacterFunctions::isLetterOrDigit(static_cast<char>(code)));
    }

    void release_all_keys(bool commit) {
        if (!commit) {
            if (live_key) for (const auto& item : held_keys) live_key(item.second.pitch, 0);
            held_keys.clear();
        }
        while (!held_keys.empty()) release_key(held_keys.begin()->first);
        step_chord = false;
    }

    std::int64_t step_length() const { return snap > 0 ? snap : last_duration; }

    bool step_insert(const MidiSource& source, unsigned pitch) {
        if (step_cursor >= source.length.value) {
            if (report) report("Step recording reached the end of the clip. Click the ruler to move the step cursor.");
            return false;
        }
        const auto duration = std::min(step_length(), source.length.value - step_cursor);
        return add_note(source.id, {{step_cursor}, {duration}, pitch, velocity});
    }

    bool add_note(SourceId source, NoteData note) {
        try {
            const std::array<Command, 1> commands{AddSourceNote{source, note}};
            state.commit(commands, state.view.revision);
            return true;
        } catch (const std::exception& e) {
            if (report) report(error_text(e));
            return false;
        }
    }

    void reveal(int pitch) {
        const auto rows = visible_rows();
        if (pitch > top_pitch) top_pitch = std::min(127, pitch);
        else if (pitch <= top_pitch - rows) top_pitch = std::clamp(pitch + rows - 1, 0, 127);
    }

    void play_key_at(int y_position) {
        const auto pitch = pitch_at(y_position);
        if (audition_key == pitch) return;
        audition_key = pitch;
        if (audition) audition(static_cast<unsigned>(pitch), velocity);
        repaint();
    }

    juce::Rectangle<int> strip() const {
        return {0, notes_bottom(), std::max(0, getWidth() - keyboard_width), getHeight() - notes_bottom()};
    }
    static juce::Point<int> in_grid(const juce::MouseEvent& e) { return e.getPosition().translated(-keyboard_width, 0); }

    template<class Action> void guarded(Action&& action) {
        try { action(); } catch (const std::exception& e) { if (report) report(error_text(e)); }
    }

    // The strip's name opens its menu. The LED is lit while the source holds controls.
    void draw_strip_header(juce::Graphics& g, const Palette& p, const MidiSource& source) const {
        const auto top = notes_bottom();
        const auto name = controls.control ? ControlLaneEditor::label(*controls.control) : juce::String("Velocity");
        g.setColour(p.well);
        g.fillRoundedRectangle(4.0f, static_cast<float>(top + 4), static_cast<float>(keyboard_width - 9), 18.0f, 3.0f);
        text(g, name, {8, top + 4, keyboard_width - 26, 18}, controls.control ? p.accent : p.muted, 10, true);
        juce::Path arrow;
        const auto right = static_cast<float>(keyboard_width - 10), middle = static_cast<float>(top + 13);
        arrow.addTriangle(right - 7, middle - 2, right, middle - 2, right - 3.5f, middle + 3);
        g.setColour(p.muted);
        g.fillPath(arrow);
        const auto lit = !source.controls.empty();
        g.setColour(lit ? p.meter : p.line);
        g.fillEllipse(static_cast<float>(keyboard_width - 14), static_cast<float>(getHeight() - 14), 6.0f, 6.0f);
        const auto range = controls.control ? control_range(*controls.control) : std::pair{1, 127};
        const auto value = [&](int raw) { return controls.control ? ControlLaneEditor::value_text(*controls.control, raw) : juce::String(raw); };
        text(g, value(range.second), {9, top + 24, keyboard_width - 12, 13}, p.muted, 10);
        text(g, value(range.first), {9, getHeight() - 17, keyboard_width - 24, 13}, p.muted, 10);
    }

    void strip_menu() {
        const auto v = state.selection.editing(*state.view.project);
        if (!v.source) return;
        const auto guard = juce::Component::SafePointer<PianoRoll>(this);
        controls.menu(*v.source, [guard, source = v.source->id, revision = state.view.revision,
                                  generation = state.generation](std::optional<unsigned> chosen, bool clear) {
            if (!guard) return;
            if (!clear) { guard->show_control(chosen); return; }
            if (guard->state.generation != generation || guard->state.view.revision != revision) return;
            if (const auto* current = find_source(*guard->state.view.project, source))
                guard->guarded([&] { guard->controls.clear(*current); });
            guard->repaint();
        });
    }

    int notes_bottom() const { return std::max(ruler_height, getHeight() - velocity_height); }
    int visible_rows() const { return std::max(1, (notes_bottom() - ruler_height) / pitch_height); }
    int y(int pitch) const { return ruler_height + (top_pitch - pitch) * pitch_height; }
    int pitch_at(int coordinate) const {
        return std::clamp(top_pitch - (std::max(ruler_height, coordinate) - ruler_height) / pitch_height, 0, 127);
    }
    bool moving() const { return gesture && gesture->changed &&
        (gesture->mode == Mode::move || gesture->mode == Mode::resize); }
    int handle_offset(std::size_t index) const { return static_cast<int>(index % 5) * 3; }
    juce::Rectangle<int> drag_box() const { return juce::Rectangle<int>(gesture->origin, gesture->point); }

    NoteData adjusted(const Note& note) const {
        auto n = note.data;
        const auto& d = *gesture;
        if (d.mode == Mode::move) {
            n.start.value += d.delta;
            n.pitch = static_cast<unsigned>(static_cast<int>(n.pitch) + d.pitch_delta);
        }
        if (d.mode == Mode::resize) n.duration.value += d.delta;
        if (d.mode == Mode::velocity)
            n.velocity = static_cast<unsigned>(std::clamp(static_cast<int>(n.velocity) + d.velocity_delta, 1, 127));
        return n;
    }

    juce::Rectangle<float> note_box(const NoteData& n) const {
        const auto x = timeline.x(n.start.value);
        return {x + 0.5f, static_cast<float>(y(static_cast<int>(n.pitch)) + 1),
                std::max(3.0f, timeline.x(n.start.value + n.duration.value) - x - 1),
                static_cast<float>(pitch_height - 2)};
    }

    bool resize_edge(const Note& note, int x) const {
        const auto box = note_box(note.data);
        const float width = std::clamp(box.getWidth() * 0.30f, 1.0f, 6.0f);
        return x - keyboard_width >= box.getRight() - width;
    }

    void cycle_note(juce::Point<int> point, const MidiSource& clip) {
        const Note* first = nullptr;
        const Note* next = nullptr;
        bool passed_selected = false;
        for (auto it = clip.notes.rbegin(); it != clip.notes.rend(); ++it) {
            if (!note_box(it->data).contains(static_cast<float>(point.x - keyboard_width), static_cast<float>(point.y)))
                continue;
            if (!first) first = &*it;
            if (passed_selected) { next = &*it; break; }
            passed_selected = state.selection.notes.contains(it->id);
        }
        const auto* picked = next != nullptr ? next : first;
        if (picked) {
            state.selection.notes = {picked->id};
            state.publish();
        }
    }

    const Note* note_hit(juce::Point<int> point, const MidiSource& clip) const {
        if (point.y < ruler_height || point.y >= notes_bottom()) return nullptr;
        const Note* top = nullptr;
        for (auto it = clip.notes.rbegin(); it != clip.notes.rend(); ++it) {
            if (!note_box(it->data).contains(static_cast<float>(point.x - keyboard_width), static_cast<float>(point.y)))
                continue;
            if (state.selection.notes.contains(it->id)) return &*it;
            if (!top) top = &*it;
        }
        return top;
    }

    int velocity_top(unsigned v) const { return getHeight() - 5 - static_cast<int>(v) * (velocity_height - 12) / 127; }
    const Note* velocity_hit(juce::Point<int> point, const MidiSource& clip) const {
        const Note* result = nullptr;
        float minimum = 100.0f;
        for (std::size_t index = 0; index < clip.notes.size(); ++index) {
            const auto& n = clip.notes[index];
            const auto dx = std::abs(keyboard_width + timeline.x(n.data.start.value) + handle_offset(index) - point.x);
            const auto dy = std::abs(velocity_top(n.data.velocity) - point.y);
            const auto score = dx * 2 + static_cast<float>(dy) * 0.34f;
            if (dx <= 9 && point.y >= velocity_top(n.data.velocity) - 8 && score <= minimum) {
                result = &n;
                minimum = score;
            }
        }
        return result;
    }

    void draw_note(juce::Graphics& g, const Palette& p, const NoteData& n, bool selected, float alpha) const {
        const auto box = note_box(n);
        if (box.getRight() < 0 || box.getX() >= getWidth() - keyboard_width ||
            box.getBottom() < ruler_height || box.getY() >= notes_bottom()) return;
        const auto checked = key_check.check(n.pitch);
        const bool outside = checked.has_value() && !checked->in_key;
        g.setColour((selected ? p.accent : track_colour(state.selection.track.value))
                        .withAlpha((0.55f + static_cast<float>(n.velocity) / 300.0f) * alpha));
        g.fillRoundedRectangle(box, 2.0f);
        if (outside) {
            {
                juce::Graphics::ScopedSaveState hatch_guard(g);
                g.reduceClipRegion(box.toNearestInt());
                g.setColour((selected ? p.well : p.ink).withAlpha(0.24f * alpha));
                const float h = box.getHeight();
                for (float hx = box.getX() - h; hx < box.getRight() + h; hx += 6.0f)
                    g.drawLine(hx, box.getBottom(), hx + h, box.getY(), 1.0f);
            }
            juce::Path border, dashed;
            border.addRoundedRectangle(box, 2.0f);
            constexpr float dashes[]{3.0f, 2.5f};
            juce::PathStrokeType(selected ? 1.4f : 1.1f).createDashedStroke(dashed, border, dashes, 2);
            g.setColour((selected ? p.ink : p.focus).withAlpha(0.95f * alpha));
            g.fillPath(dashed);
            const float radius = box.getWidth() >= 10.0f ? std::min(3.0f, box.getHeight() * 0.28f) : 2.5f;
            const float cx = box.getWidth() >= 10.0f ? box.getX() + 4.5f : box.getCentreX();
            const float cy = box.getWidth() >= 10.0f ? box.getCentreY() : box.getY() + 1.5f;
            juce::Path diamond;
            diamond.startNewSubPath(cx, cy - radius);
            diamond.lineTo(cx + radius, cy);
            diamond.lineTo(cx, cy + radius);
            diamond.lineTo(cx - radius, cy);
            diamond.closeSubPath();
            g.setColour(p.focus.withAlpha(alpha));
            g.fillPath(diamond);
            g.setColour(p.well.withAlpha(0.9f * alpha));
            g.strokePath(diamond, juce::PathStrokeType(0.9f));
        } else {
            g.setColour((selected ? p.ink : p.accent).withAlpha(alpha * 0.8f));
            g.drawRoundedRectangle(box, 2.0f, selected ? 1.25f : 0.6f);
        }
        if (selected && box.getWidth() > 12) g.fillRect(box.getRight() - 3, box.getY() + 2, 1.0f, box.getHeight() - 4);
        if (box.getWidth() > 46 && pitch_height >= 13) {
            juce::String label = pitch_name(static_cast<int>(n.pitch));
            if (checked && checked->heard_note != static_cast<int>(n.pitch)) {
                const auto heard = juce::String(midi_note_name(checked->heard_note));
                if (box.getWidth() > 78) label += " -> " + heard;
                else label = "-> " + heard;
            }
            auto label_box = box.toNearestInt().reduced(5, 0);
            if (outside) label_box.removeFromLeft(6);
            text(g, label, label_box, juce::Colours::white, 10, true);
        }
    }

    void draw_velocity(juce::Graphics& g, const Palette& p, const Note& n, bool selected, int offset) const {
        const auto x = timeline.x(n.data.start.value) + static_cast<float>(offset);
        const auto top = velocity_top(n.data.velocity);
        if (x < -5 || x > getWidth() - keyboard_width + 3.0f) return;
        g.setColour((selected ? p.accent : track_colour(state.selection.track.value)).withAlpha(selected ? 1.0f : 0.55f));
        g.fillRect(x, static_cast<float>(top), selected ? 3.0f : 2.0f, static_cast<float>(getHeight() - 4 - top));
        g.fillEllipse(x - 2, static_cast<float>(top - 2), 6.0f, 6.0f);
    }

    void note_menu(juce::Point<int> anchor) {
        juce::PopupMenu m;
        m.addItem(2, "Note Properties...", state.selection.notes.size() == 1);
        m.addItem(1, "Delete Selected Notes");
        const auto guard = juce::Component::SafePointer<PianoRoll>(this);
        const auto saved = state.selection.notes;
        const auto revision = state.view.revision;
        const auto generation = state.generation;
        m.showMenuAsync({},         [guard, saved, revision, generation, anchor](int result) {
            if (!guard || guard->state.generation != generation || guard->state.view.revision != revision) return;
            if (result == 2 && guard->properties) guard->properties(anchor);
            if (result != 1) return;
            try {
                std::vector<Command> commands;
                for (const auto id : saved) commands.emplace_back(RemoveNote{id});
                guard->state.commit(commands, revision);
            } catch (const std::exception& e) { if (guard->report) guard->report(error_text(e)); }
        });
    }
};

} // namespace kj::ui
