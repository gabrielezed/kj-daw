#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"
#include <charconv>

namespace kj::ui {

class Inspector final : public juce::Component {
public:
    Inspector(WorkspaceState& model, Theme& appearance) : state(model), theme(appearance) {
        setTitle("Selection inspector");
        for (auto& field : fields) {
            addChildComponent(field.label);
            addChildComponent(field.edit);
            field.edit.setTextToShowWhenEmpty("", {});
            field.edit.onReturnKey = [this, &field] {
                if (field.write) field.write(field.edit.getText());
                refresh(true);
                if (auto* owner = getParentComponent()) owner->grabKeyboardFocus();
            };
            field.edit.onEscapeKey = [this] {
                refresh(true);
                if (dismiss) dismiss();
            };
        }
    }

    std::function<void(const juce::String&)> report;
    std::function<void()> dismiss;

    void apply_theme(const Palette& p) {
        for (auto& field : fields) field.edit.applyColourToAllText(p.ink);
    }

    void refresh(bool force = false) {
        if (!force && std::ranges::any_of(fields, [](const auto& f) { return f.edit.hasKeyboardFocus(true); })) return;
        used = 0;
        const auto& project = *state.view.project;
        const auto target = state.selection.editing(project);
        const auto track = std::ranges::find(project.tracks, state.selection.track, &Track::id);
        title = "Project";
        if (target.source && state.selection.piano && state.selection.notes.size() == 1) {
            const auto found = std::ranges::find(target.source->notes, *state.selection.notes.begin(), &Note::id);
            if (found != target.source->notes.end()) {
                const auto note = *found;
                title = "MIDI Note";
                add("Pitch (0-127)", juce::String(note.data.pitch), [this, note](auto value) {
                    number_note(note, value, &NoteData::pitch, 0, 127);
                });
                add("Start (beats)", beats(note.data.start), [this, note](auto value) {
                    tick_note(note, value, &NoteData::start);
                });
                add("Length (beats)", beats(note.data.duration), [this, note](auto value) {
                    tick_note(note, value, &NoteData::duration);
                });
                add("Velocity (1-127)", juce::String(note.data.velocity), [this, note](auto value) {
                    number_note(note, value, &NoteData::velocity, 1, 127);
                });
            }
        }
        if (used == 0 && target.clip) {
            const auto clip = target.clip->id;
            const auto owner = target.track->id;
            title = "MIDI Clip";
            add("Name", target.clip->name, [this, clip](auto value) { dispatch(RenameClip{clip, value.toStdString()}); });
            add("Start (beats)", beats(target.clip->start), [this, clip, owner](auto value) {
                if (const auto tick = parse_tick(value)) dispatch(MoveClip{clip, owner, *tick});
            });
            add("Length (beats)", beats(target.clip->length), [this, clip](auto value) {
                if (const auto tick = parse_tick(value)) dispatch(ResizeClip{clip, *tick});
            });
            add("Pattern", target.source->name, {});
        }
        if (used == 0 && target.source) {
            const auto id = target.source->id;
            title = "MIDI Pattern";
            add("Name", target.source->name, [this, id](auto value) { dispatch(RenameSource{id, value.toStdString()}); });
            add("Length (beats)", beats(target.source->length), [this, id](auto value) {
                if (const auto tick = parse_tick(value)) dispatch(ResizeSource{id, *tick});
            });
            add("Placements", juce::String(state.uses(id)), {});
            add("Notes", juce::String(target.source->notes.size()), {});
        }
        if (used == 0 && track != project.tracks.end()) {
            const auto id = track->id;
            title = "Track";
            add("Name", track->name, [this, id](auto value) { dispatch(RenameTrack{id, value.toStdString()}); });
            add("Clips", juce::String(track->clips.size()), {});
        }
        if (used == 0) {
            add("Name", project.name, {});
            add("Initial tempo (BPM)", juce::String(project.initial_tempo() / 1000.0, 3), [this, id = project.tempos.front().id](auto value) {
                const auto bpm = parse(value);
                if (!bpm || *bpm < min_tempo / 1000.0 || *bpm > max_tempo / 1000.0)
                    error("Tempo must be between 10 and 999 BPM.");
                else dispatch(EditTempoPoint{id, static_cast<unsigned>(std::lround(*bpm * 1000))});
            });
            add("Tracks", juce::String(project.tracks.size()), {});
        }
        for (std::size_t i = 0; i < fields.size(); ++i) {
            fields[i].label.setVisible(i < used);
            fields[i].edit.setVisible(i < used);
        }
        setSize(getWidth(), static_cast<int>(used) * 52 + 46);
        resized();
        repaint();
    }

    void resized() override {
        int y = 44;
        for (auto& field : fields) {
            field.label.setBounds(11, y, getWidth() - 22, 17);
            field.edit.setBounds(12, y + 18, getWidth() - 24, 27);
            y += 52;
        }
    }

    void paint(juce::Graphics& g) override {
        const auto& p = theme.colors;
        g.fillAll(p.panel);
        g.setColour(p.line);
        g.drawVerticalLine(0, 0, static_cast<float>(getHeight()));
        g.drawHorizontalLine(32, 0, static_cast<float>(getWidth()));
        text(g, title, {12, 0, getWidth() - 22, 32}, p.ink, 13, true);
    }

    static std::optional<double> parse(const juce::String& value) {
        const auto input = value.trim().toStdString();
        double result{};
        const auto res = std::from_chars(input.data(), input.data() + input.size(), result);
        if (res.ec != std::errc{} || res.ptr != input.data() + input.size() || !std::isfinite(result))
            return {};
        return result;
    }

private:
    struct Field {
        juce::Label label;
        juce::TextEditor edit;
        std::function<void(juce::String)> write;
    };

    WorkspaceState& state;
    Theme& theme;
    std::array<Field, 4> fields;
    std::size_t used{};
    juce::String title;

    static juce::String beats(Tick tick) { return juce::String(static_cast<double>(tick.value) / ticks_per_quarter, 6); }

    void add(juce::String label, juce::String value, std::function<void(juce::String)> write) {
        auto& f = fields[used++];
        f.label.setFont(font(11));
        f.label.setText(label, juce::dontSendNotification);
        f.edit.setTitle(label);
        f.edit.setReadOnly(!write);
        f.edit.setWantsKeyboardFocus(static_cast<bool>(write));
        f.edit.setText(value, false);
        f.edit.setFont(font(13));
        f.write = std::move(write);
    }

    void error(const juce::String& message) { if (report) report(message); }

    void dispatch(const Command& command) {
        try { state.commit({command}); } catch (const std::exception& e) { error(error_text(e)); }
    }

    std::optional<Tick> parse_tick(const juce::String& value) {
        const auto parsed = parse(value);
        if (!parsed || *parsed < 0 || *parsed > static_cast<double>(max_tick) / ticks_per_quarter) {
            error("Enter a non-negative number of beats.");
            return {};
        }
        return Tick{std::llround(*parsed * ticks_per_quarter)};
    }

    void number_note(Note note, const juce::String& value, unsigned NoteData::* member, unsigned min, unsigned max) {
        const auto parsed = parse(value);
        if (!parsed || *parsed < min || *parsed > max || std::floor(*parsed) != *parsed) {
            error("Enter a whole number within the displayed range.");
            return;
        }
        note.data.*member = static_cast<unsigned>(*parsed);
        dispatch(EditNote{note.id, note.data});
    }

    void tick_note(Note note, const juce::String& value, Tick NoteData::* member) {
        if (const auto tick = parse_tick(value)) {
            note.data.*member = *tick;
            dispatch(EditNote{note.id, note.data});
        }
    }
};

} // namespace kj::ui
