#pragma once

#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"
#include "ItemSound.hpp"
#include "SampleListener.hpp"

#include <kj/fit.hpp>

namespace kj::ui {

template<class Items, class Value, class Field = std::identity> bool holds(const Items& items, const Value& value, Field field = {}) {
    return std::ranges::find(items, value, field) != std::ranges::end(items);
}

// One transposition: the lamp glows with how well it fits, and says so in numbers.
struct ShiftLamp final : juce::Button {
    explicit ShiftLamp(Theme& appearance) : Button("Shift"), theme(appearance) { setWantsKeyboardFocus(true); }

    void show(int shift, std::optional<double> value, double brightness, int place) {
        semitones = shift, score = value, glow = brightness, rank = place;
        const auto name = label() + (shift == 0 ? "" : std::abs(shift) == 1 ? " semitone" : " semitones");
        setTitle("Transpose " + name + (score ? ", fit " + juce::String(juce::roundToInt(*score)) : juce::String()) +
                 (rank ? ", proposal " + juce::String(rank) : juce::String()));
        setTooltip(getTitle());
        setEnabled(value.has_value());
        repaint();
    }
    juce::String label() const { return semitones > 0 ? "+" + juce::String(semitones) : juce::String(semitones); }

    void paintButton(juce::Graphics& g, bool hover, bool) override {
        const auto area = getLocalBounds().toFloat().reduced(1);
        if (getToggleState() || hover || hasKeyboardFocus(false)) {
            g.setColour(getToggleState() ? theme.colors.accent.withAlpha(0.18f) : theme.colors.ink.withAlpha(0.07f));
            g.fillRoundedRectangle(area, 4);
            g.setColour(hasKeyboardFocus(false) ? theme.colors.focus : getToggleState() ? theme.colors.accent : theme.colors.line);
            g.drawRoundedRectangle(area, 4, 1);
        }
        const auto lamp = juce::Rectangle<float>(16, 16).withCentre({area.getCentreX(), 14});
        g.setColour(theme.colors.backdrop);
        g.fillEllipse(lamp.expanded(2));
        const auto level = isEnabled() ? static_cast<float>(glow) : 0.0f;
        if (level > 0.6f) {
            g.setColour(theme.colors.accent.withAlpha(0.5f * (level - 0.6f)));
            g.fillEllipse(lamp.expanded(5));
        }
        g.setColour(theme.colors.panel.interpolatedWith(theme.colors.accent.brighter(0.35f), level));
        g.fillEllipse(lamp);
        g.setColour(rank ? theme.colors.focus : theme.colors.line);
        g.drawEllipse(lamp, rank ? 2.0f : 1.0f);
        ui::text(g, label(), {0, 27, getWidth(), 14}, isEnabled() ? theme.colors.ink : theme.colors.muted, 12, true, juce::Justification::centred);
        ui::text(g, score ? juce::String(juce::roundToInt(*score)) : juce::String("-"), {0, 40, getWidth(), 12}, theme.colors.muted, 10, false,
             juce::Justification::centred);
    }

private:
    Theme& theme;
    int semitones{}, rank{};
    std::optional<double> score;
    double glow{};
};

// "Does it fit here?" (ADR-063): advice about an audio item over what plays under it. It listens when asked, says why,
// and changes the item only with Apply, in one undo step. Afterwards the choice stands until the item, the base or the
// question changes.
class FitPanel final : public juce::Component {
    WorkspaceState& state;
    Theme& theme;
    ItemSound& sound;
    AudioRegionId region;

public:
    static constexpr int height = 152;

    FitPanel(WorkspaceState& workspace, Theme& appearance, ItemSound& output, AudioRegionId id)
        : state(workspace), theme(appearance), sound(output), region(id) {
        ask.setTitle("Does it fit here?");
        ask.onClick = [this] {
            if (listener.busy()) listener.cancel();
            else listen();
        };
        base_button.setTitle("Tracks to compare with");
        base_button.setTooltip("Compares with everything that sounds under the item, or only with the tracks you choose");
        base_button.onClick = [this] { choose_base(); };
        attempt.setTitle("Try the chosen transposition");
        attempt.setTooltip("Plays the item as it would sound with this choice, over the base. The project does not change");
        attempt.onClick = [this] { listen_to_choice(); };
        apply.setTitle("Apply the chosen transposition");
        apply.setTooltip("Sets pitch, length and start of the item in one undo step");
        apply.onClick = [this] { write(); };
        for (std::size_t i = 0; i < lamps.size(); ++i) {
            lamps[i].show(static_cast<int>(i) - fit_reach, {}, 0, 0);
            lamps[i].onClick = [this, i] { choose(static_cast<int>(i) - fit_reach); };
            addAndMakeVisible(lamps[i]);
        }
        for (auto* item : std::initializer_list<juce::Component*>{&ask, &base_button, &attempt, &apply}) addAndMakeVisible(item);
        listener.changed = [this] { refresh(); };
        refresh();
    }

    void listen() {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        std::erase_if(base, [&](TrackId id) { return !holds(state.view.project->tracks, id, &Track::id); });
        auto found = std::make_shared<FitReport>();
        noted = state.view.project;
        result.reset();
        listener.run([found, project = noted, request = FitRequest{region, base}, devices = state.devices, domain = sound.domain](std::stop_token stop) {
            *found = fit_item(*project, request, devices, domain, stop);
        }, [this, found](const juce::String& error) {
            if (error.isNotEmpty()) {
                noted.reset();
                if (report) report(error);
                return;
            }
            result = std::move(*found);
            if (result->notes.answer == FitAnswer::not_assessable && result->rhythm &&
                result->rhythm->answer != RhythmFitAnswer::not_assessable) {
                reasons.clear();
                for (const auto& [code, reason] : fit_reasons(*noted, *result))
                    if (code.starts_with("tempo-")) reasons.emplace_back(code, reason);
                for (const auto& entry : fit_rhythm_reasons(*result->rhythm)) reasons.push_back(entry);
            } else {
                reasons = fit_reasons(*noted, *result);
            }
            choose(0);
            if (heard) heard(*result);
        });
    }
    // After each change of the project. Advice about another situation is taken back.
    void follow() {
        if (noted && noted != state.view.project && !same_question()) {
            listener.cancel();
            const bool had = result.has_value();
            result.reset();
            noted.reset();
            stale = had;
        }
        refresh();
    }
    void close() { listener.stop(); }
    void show_playing() {
        if (trying && !(sound.playing && sound.playing())) trying = false;
        attempt.setToggleState(trying, juce::dontSendNotification);
        attempt.setButtonText(trying ? "STOP" : "TRY");
    }

    bool busy() const noexcept { return listener.busy(); }
    const std::optional<FitReport>& answer() const noexcept { return result; }
    const std::vector<FitClash>& clashes() const noexcept { return shown; }
    int chosen() const noexcept { return shift; }
    void choose(int semitones) {
        shift = semitones;
        point = {};
        shown.clear();
        if (result) shown = semitones == 0 ? result->notes.clashes : find_clashes(result->sample, result->base, semitones, result->accent);
        refresh();
    }
    // Where a clash lies in the recording, and in the project as the item plays now.
    FrameRange source(const FitClash& clash) const {
        const auto* item = find_region(*state.view.project, region);
        const auto* asset = item ? find_asset(*state.view.project, item->asset) : nullptr;
        if (!asset || !result) return {};
        const auto frame = [&](double seconds) {
            const auto into = std::min(static_cast<std::uint64_t>(std::max(0.0, seconds) * asset->metadata.rate * unit_stretch / result->stretch), item->frames);
            return item->reversed ? item->offset + item->frames - into : item->offset + into;
        };
        const auto from = frame(clash.start), to = frame(clash.end);
        return {std::min(from, to), std::max(from, to)};
    }
    void go_to(std::size_t index) {
        const auto* item = find_region(*state.view.project, region);
        if (!result || !item || index >= shown.size()) return;
        const auto& clash = shown[index];
        const auto& project = *state.view.project;
        const auto* asset = find_asset(project, item->asset);
        const TempoIndex clock(project.tempos, asset->metadata.rate);
        const auto into = static_cast<std::uint64_t>(std::llround(clash.start * asset->metadata.rate * item->stretch / result->stretch));
        const auto tick = clock.tick({clock.frame(item->start).value + into});
        const auto place = fit_position(MeterIndex(project.meters), tick);
        const auto track = std::ranges::find(project.tracks, TrackId{clash.track}, &Track::id);
        point = note_name(std::clamp(clash.sample, 0, 127)) + " over " + note_name(std::clamp(clash.base, 0, 127)) +
                (track == project.tracks.end() ? juce::String() : " of " + juce::String(track->name)) + " at bar " +
                juce::String(place.bar) + ", beat " + juce::String(place.beat);
        if (sound.go) sound.go(tick);
        repaint();
    }

    juce::String headline() const {
        if (listener.busy()) return "Listening to the item and the base...";
        if (stale) return "The project has changed. Ask again";
        if (!result) return "Compares the notes of this item with what plays under it";
        if (applied()) return "Applied. Undo brings back what it was";
        switch (result->notes.answer) {
        case FitAnswer::fits: return "Fits well";
        case FitAnswer::some_clashes: return "Some clashes";
        case FitAnswer::many_clashes: return "Many clashes";
        case FitAnswer::not_assessable:
            if (result->rhythm && result->rhythm->answer != RhythmFitAnswer::not_assessable) {
                switch (result->rhythm->answer) {
                case RhythmFitAnswer::sits_well: return "Rhythm: sits well";
                case RhythmFitAnswer::crowded: return "Rhythm: crowded";
                case RhythmFitAnswer::off_groove: return "Rhythm: off groove";
                case RhythmFitAnswer::not_assessable: break;
                }
            }
            return "Cannot tell";
        }
        return {};
    }

    void paint(juce::Graphics& g) override {
        const bool rhythm_assessed = result && result->notes.answer == FitAnswer::not_assessable &&
                                     result->rhythm && result->rhythm->answer != RhythmFitAnswer::not_assessable;
        const auto fits = result && (result->notes.answer == FitAnswer::fits ||
                                     (rhythm_assessed && result->rhythm->answer == RhythmFitAnswer::sits_well));
        const auto colour = !result ? theme.colors.backdrop : applied() || fits ? theme.colors.meter :
            rhythm_assessed ? (result->rhythm->answer == RhythmFitAnswer::crowded ? theme.colors.focus : theme.colors.danger) :
            result->notes.answer == FitAnswer::not_assessable ? theme.colors.muted :
            result->notes.answer == FitAnswer::some_clashes ? theme.colors.focus : theme.colors.danger;
        g.setColour(colour);
        g.fillEllipse(124, 8, 10, 10);
        text(g, headline(), {142, 0, base_button.getX() - 150, 26}, theme.colors.ink, result ? 14.0f : 12.0f, result.has_value());
        if (!result) return;
        const auto line = [&](int row, const juce::String& what, juce::Colour ink) {
            text(g, what, {4, 30 + 17 * row, getWidth() - 8, 17}, ink, 12);
        };
        int row = 0;
        if (point.isNotEmpty()) line(row++, point, theme.colors.focus);
        for (const auto& [code, reason] : reasons)
            if (row < 3) line(row++, juce::String::fromUTF8(reason.c_str()), theme.colors.ink);
    }
    void resized() override {
        ask.setBounds(0, 0, 112, 26);
        base_button.setBounds(getWidth() - 190, 1, 190, 24);
        const int width = 46;
        for (std::size_t i = 0; i < lamps.size(); ++i) lamps[i].setBounds(static_cast<int>(i) * width, 92, width - 2, 56);
        apply.setBounds(getWidth() - 112, 122, 112, 26);
        attempt.setBounds(getWidth() - 112, 92, 112, 26);
    }

    std::function<void(const juce::String&)> report;
    std::function<void()> changed;                 // Of what is shown
    std::function<void(const FitReport&)> heard;
    LampButton ask{theme, "FITS HERE?", "Listens to this item over the base and says how well they go together. Nothing changes"};
    juce::TextButton base_button, attempt{"TRY"}, apply{"APPLY"};
    std::array<ShiftLamp, fit_shifts> lamps = make(std::make_index_sequence<fit_shifts>());

private:
    std::vector<TrackId> base;
    std::shared_ptr<const Project> noted; // The project it listened to
    std::optional<FitReport> result;
    std::vector<std::pair<std::string_view, std::string>> reasons;
    std::vector<FitClash> shown;
    juce::String point;
    int shift{};
    bool stale{}, trying{};
    SampleListener listener; // Last, so it stops before anything it refers to.

    ShiftLamp lamp(std::size_t) { return ShiftLamp{theme}; }
    template<std::size_t... I> std::array<ShiftLamp, fit_shifts> make(std::index_sequence<I...>) {
        return {lamp(I)...};
    }

    FitReport::Change now(const AudioRegion& item) const { return {item.stretch, item.pitch, item.start}; }
    bool applied() const {
        const auto* item = find_region(*state.view.project, region);
        return result && item && now(*item) != result->current && now(*item) == result->change(shift);
    }
    // Pitch, length and start may be the advice itself. Level, colour and fades of the item do not change the notes.
    bool same_question() const {
        const auto* before = find_region(*noted, region);
        const auto* after = find_region(*state.view.project, region);
        if (!before || !after) return false;
        if (after->start != before->start && (!result || after->start != result->change(0).start)) return false;
        auto old = *noted;
        for (auto& track : old.tracks)
            for (auto& item : track.regions)
                if (item.id == region) {
                    item.stretch = after->stretch, item.pitch = after->pitch, item.start = after->start;
                    item.gain = after->gain, item.muted = after->muted, item.colour = after->colour;
                    item.fade_in = after->fade_in, item.fade_out = after->fade_out;
                    std::ranges::sort(track.regions, {}, [](const AudioRegion& r) { return r.id.value; });
                }
        auto next = *state.view.project;
        for (auto& track : next.tracks)
            if (holds(track.regions, region, &AudioRegion::id))
                std::ranges::sort(track.regions, {}, [](const AudioRegion& r) { return r.id.value; });
        return old == next;
    }

    void refresh() {
        if (listener.busy() || result) stale = false;
        const auto* item = find_region(*state.view.project, region);
        const auto answered = result && result->notes.answer != FitAnswer::not_assessable;
        double low = 100, high = 0;
        if (answered)
            for (const auto& entry : result->notes.shifts) low = std::min(low, entry.score), high = std::max(high, entry.score);
        for (std::size_t i = 0; i < lamps.size(); ++i) {
            const auto semitones = static_cast<int>(i) - fit_reach;
            if (answered) {
                const auto& proposals = result->notes.proposals;
                const auto place = std::ranges::find(proposals, semitones);
                const auto score = result->notes.shifts[i].score;
                lamps[i].show(semitones, score, high > low ? (score - low) / (high - low) : 1,
                              place == proposals.end() ? 0 : static_cast<int>(place - proposals.begin()) + 1);
            } else {
                lamps[i].show(semitones, {}, 0, 0);
            }
            lamps[i].setToggleState(answered && semitones == shift, juce::dontSendNotification);
        }
        ask.setName(listener.busy() ? "CANCEL" : "FITS HERE?");
        ask.setToggleState(result.has_value(), juce::dontSendNotification);
        base_button.setButtonText(base.empty() ? juce::String("BASE: ALL TRACKS") : "BASE: " + juce::String(int(base.size())) + (base.size() == 1 ? " TRACK" : " TRACKS"));
        attempt.setEnabled(result && item);
        apply.setEnabled(result && item && result->change(shift) != now(*item));
        show_playing();
        repaint();
        if (changed) changed();
    }
    void choose_base() {
        juce::PopupMenu menu;
        menu.addItem(1, "Everything under the item", true, base.empty());
        menu.addSeparator();
        const auto& tracks = state.view.project->tracks;
        for (std::size_t i = 0; i < tracks.size(); ++i)
            menu.addItem(static_cast<int>(i) + 2, juce::String(tracks[i].name), true, holds(base, tracks[i].id));
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(base_button), [self = juce::Component::SafePointer(this)](int choice) {
            if (!self || choice == 0) return;
            const auto& now = self->state.view.project->tracks;
            const auto index = static_cast<std::size_t>(choice - 2);
            if (choice == 1) self->use_base({});
            else if (index < now.size()) {
                auto next = self->base;
                if (const auto old = std::ranges::find(next, now[index].id); old != next.end()) next.erase(old);
                else next.push_back(now[index].id);
                self->use_base(std::move(next));
            }
        });
    }

public:
    // Another base is another question.
    void use_base(std::vector<TrackId> tracks) {
        if (tracks == base) return;
        base = std::move(tracks);
        const bool asked = listener.busy() || result;
        listener.cancel();
        result.reset();
        noted.reset();
        if (asked) listen();
        else refresh();
    }

private:
    void listen_to_choice() {
        if (trying && sound.playing && sound.playing()) {
            sound.stop();
            trying = false;
            return show_playing();
        }
        if (!result || !sound.play_version) return;
        try {
            const auto change = result->change(shift);
            auto version = std::make_shared<const Project>(fit_preview(*state.view.project, region, change, base));
            const auto* item = find_region(*version, region);
            trying = sound.play_version(version, {item->start, region_end(*version, *item)});
        } catch (const std::exception& error) {
            if (report) report(error_text(error));
        }
        show_playing();
    }
    void write() {
        const auto* item = find_region(*state.view.project, region);
        if (!result || !item) return;
        const auto change = result->change(shift);
        std::vector<Command> commands;
        if (change.stretch != item->stretch || change.pitch != item->pitch) commands.push_back(SetRegionTimePitch{region, change.stretch, change.pitch});
        if (change.start != item->start || item->snap) // A new length keeps the snap point in place, not the start.
            for (const auto& track : state.view.project->tracks)
                if (holds(track.regions, region, &AudioRegion::id)) commands.push_back(MoveAudioRegion{region, track.id, change.start});
        if (commands.empty()) return;
        try { state.commit(commands, state.view.revision); }
        catch (const std::exception& error) { if (report) report(error_text(error)); }
        follow();
    }
};

} // namespace kj::ui
