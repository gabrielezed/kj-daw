#pragma once

#include "../components/LampButton.hpp"
#include "ItemSound.hpp"

#include <kj/session.hpp>
#include <kj/sample_analysis.hpp>

#include <cmath>
#include <numeric>

namespace kj::ui {

// The tempo of a recording (ADR-063). KJ proposes up to three tempos, the musician listens with a click on each beat,
// corrects them and confirms one. Only Confirm and Clear change the project, through `assets.set-tempo` and
// `assets.clear-tempo`.
class TempoPanel final : public juce::Component {
    Theme& theme;
    ItemSound& sound;

public:
    static constexpr int height = 160;

    TempoPanel(Theme& appearance, ItemSound& output) : theme(appearance), sound(output) {
        bpm.setTitle("Tempo of the recording in BPM");
        bpm.setTooltip("Type a tempo, or pick a proposal");
        bpm.setFont(font(24, true));
        bpm.setJustification(juce::Justification::centred);
        bpm.setInputRestrictions(7, "0123456789.,");
        bpm.setTextToShowWhenEmpty("--", theme.colors.muted);
        bpm.onReturnKey = bpm.onFocusLost = [this] { typed(); };
        beats.setTitle("Beats between the two marks");
        beats.setTooltip("Drag the marks over the waveform to two beats you hear, then type how many beats lie between them");
        beats.setInputRestrictions(4, "0123456789");
        beats.setJustification(juce::Justification::centred);
        beats.onReturnKey = beats.onFocusLost = [this] { counted(); };
        for (int count = 2; count <= 12; ++count) bar.addItem(juce::String(count) + " in a bar", count);
        bar.setTitle("Beats per bar");
        bar.onChange = [this] {
            if (auto next = tempo()) next->beats_per_bar = static_cast<unsigned>(bar.getSelectedId()), edit(*next);
        };
        for (std::size_t i = 0; i < options.size(); ++i) {
            options[i].onClick = [this, i] { pick(i); };
            addAndMakeVisible(options[i]);
        }
        const auto button = [this](juce::Button& item, const char* title, const char* help, auto action) {
            item.setTitle(title);
            item.setTooltip(help);
            item.onClick = action;
            addAndMakeVisible(item);
        };
        button(half, "Half the tempo", "Halves the tempo: each beat lasts twice as long", [this] { scale(0.5); });
        button(twice, "Double the tempo", "Doubles the tempo: each beat lasts half as long", [this] { scale(2); });
        button(tap, "Tap the tempo", "Tap along while the recording plays", [this] { tapped(juce::Time::getMillisecondCounterHiRes()); });
        button(play, "Play the recording alone", "Plays the recording at its own speed", [this] { listen(false); });
        button(click, "Metronome over the recording", "Plays the recording at its own speed with a click on each beat", [this] { listen(true); });
        button(confirm, "Confirm the tempo", "Keeps this tempo and first beat with the recording, for you and for agents", [this] {
            if (draft && asset && commit) commit(SetAssetTempo{asset->id, *draft});
        });
        button(clear, "Clear the tempo", "Forgets the changes, or the confirmed tempo", [this] {
            if (draft) forget();
            else if (stored() && commit) commit(ClearAssetTempo{asset->id});
        });
        for (auto* item : std::initializer_list<juce::Component*>{&bpm, &beats, &bar}) addAndMakeVisible(item);
    }

    // The recording and the part of it that the item plays, after each change of the project.
    void show(const AudioAsset* recording, FrameRange range) {
        const bool same = asset && recording && asset->id == recording->id && part == range;
        if (recording) asset = *recording;
        else asset.reset();
        part = range;
        if (!same) candidates.clear(), pulse.reset(), draft.reset(), taps.clear(), span = 0;
        if (draft && stored() && *draft == *asset->tempo) draft.reset();
        refresh();
    }
    void propose(std::vector<SampleTempo> found, std::optional<SamplePulse> moving) {
        candidates = std::move(found);
        pulse = std::move(moving);
        if (!stored() && !draft && !pulse && !candidates.empty()) pick(0);
        else refresh();
    }

    // What the panel shows: the change under way, or the confirmed tempo.
    std::optional<AssetTempo> tempo() const { return draft ? draft : asset ? asset->tempo : std::nullopt; }
    bool confirmed() const { return !draft && stored(); }
    // Two beats and how many lie between them. Moving either changes the tempo.
    struct Marks {
        double first, last; // Source frames
        unsigned beats;
    };
    std::optional<Marks> marks() const {
        const auto now = tempo();
        if (!now) return std::nullopt;
        const auto first = static_cast<double>(now->first_beat);
        return Marks{first, first + span * beat(*now), span};
    }
    void move_first(double frame) { // Keeps the tempo.
        if (auto next = tempo()) next->first_beat = inside(frame), edit(*next);
    }
    void move_last(double frame) {
        const auto now = marks();
        if (now && frame > now->first) set_marks(now->first, frame, now->beats);
    }
    void tapped(double milliseconds) {
        if (!taps.empty() && milliseconds - taps.back() > 2500) taps.clear();
        taps.push_back(milliseconds);
        if (taps.size() > 24) taps.erase(taps.begin());
        if (taps.size() < 4) return refresh();
        // The slope of a line through the taps: one late tap moves it little.
        const auto count = static_cast<double>(taps.size()), middle = (count - 1) / 2;
        const auto mean = std::accumulate(taps.begin(), taps.end(), 0.0) / count;
        double over = 0, under = 0;
        for (std::size_t i = 0; i < taps.size(); ++i) {
            const auto x = static_cast<double>(i) - middle;
            over += x * (taps[i] - mean);
            under += x * x;
        }
        set_bpm(60'000 / (over / under));
    }
    void refresh() {
        const auto now = tempo();
        if (now && span == 0) span = fitting_span(*now);
        if (!bpm.hasKeyboardFocus(true)) bpm.setText(now ? juce::String(now->milli_bpm / 1000.0, 2) : juce::String(), false);
        if (!beats.hasKeyboardFocus(true)) beats.setText(now ? juce::String(span) : juce::String(), false);
        bar.setSelectedId(now ? static_cast<int>(now->beats_per_bar) : 4, juce::dontSendNotification);
        for (std::size_t i = 0; i < options.size(); ++i) {
            const auto there = i < candidates.size();
            options[i].setEnabled(there);
            options[i].setName(there ? juce::String(candidates[i].bpm, 1) + "   " + juce::String(juce::roundToInt(candidates[i].confidence)) + "%" : juce::String("--"));
            options[i].setTitle(there ? "Tempo proposal " + options[i].getName() : juce::String("No tempo proposal"));
            options[i].setToggleState(there && now && std::abs(candidates[i].bpm - now->milli_bpm / 1000.0) < 0.05, juce::dontSendNotification);
        }
        const auto ready = asset && asset->content;
        for (auto* item : std::initializer_list<juce::Component*>{&bpm, &beats, &tap, &play}) item->setEnabled(ready);
        for (auto* item : std::initializer_list<juce::Component*>{&half, &twice, &bar, &click}) item->setEnabled(ready && now);
        confirm.setEnabled(ready && draft.has_value());
        clear.setEnabled(draft || stored());
        show_playing();
        repaint();
        if (changed) changed();
    }
    void show_playing() {
        const bool heard = started && sound.playing && sound.playing();
        if (!heard) started = false;
        play.setToggleState(heard && !clicking, juce::dontSendNotification);
        click.setToggleState(heard && clicking, juce::dontSendNotification);
    }
    juce::String status() const {
        if (draft) return stored() ? "Changed, not confirmed" : "Not confirmed. Listen with the click, then confirm";
        if (stored()) return "Confirmed";
        if (pulse) return "Moves from " + juce::String(pulse->slowest, 0) + " to " + juce::String(pulse->fastest, 0) + " BPM. Cut it into phrases";
        return "Analyze, type or tap a tempo";
    }

    void paint(juce::Graphics& g) override {
        const auto lamp = juce::Rectangle<float>(8, 8).withCentre({148, 14});
        g.setColour(confirmed() ? theme.colors.accent : draft ? theme.colors.focus : theme.colors.backdrop);
        g.fillEllipse(lamp);
        g.setColour(theme.colors.line);
        g.drawEllipse(lamp, 1);
        text(g, status(), {160, 2, getWidth() - 164, 24}, theme.colors.ink, 12);
        text(g, "BPM", {104, 24, 32, 16}, theme.colors.muted, 11);
        text(g, "beats marked", {beats.getRight() + 5, beats.getY(), 84, beats.getHeight()}, theme.colors.muted, 12);
    }
    void resized() override {
        bpm.setBounds(0, 4, 100, 40);
        const auto line = [&](int y, std::initializer_list<std::pair<juce::Component*, int>> items) {
            int x = 0;
            for (const auto& [item, width] : items) item->setBounds(x, y, width, 26), x += width + 6;
        };
        half.setBounds(142, 28, 38, 22);
        twice.setBounds(184, 28, 38, 22);
        tap.setBounds(226, 28, 54, 22);
        bar.setBounds(286, 28, 100, 22);
        const auto width = (getWidth() - 12) / 3;
        line(58, {{&options[0], width}, {&options[1], width}, {&options[2], width}});
        line(92, {{&play, 74}, {&click, 80}, {&beats, 50}});
        confirm.setBounds(0, 126, 200, 26);
        clear.setBounds(206, 126, 80, 26);
    }

    std::function<void(Command)> commit;
    std::function<void()> changed; // Of anything shown
    juce::TextEditor bpm, beats;
    juce::ComboBox bar;
    std::array<LampButton, 3> options{LampButton{theme, "--", "A tempo that fits the recording, and how clearly it is heard"},
                                      LampButton{theme, "--", "A tempo that fits the recording, and how clearly it is heard"},
                                      LampButton{theme, "--", "A tempo that fits the recording, and how clearly it is heard"}};
    juce::TextButton half{juce::String::fromUTF8("\xc3\xb7" "2")}, twice{juce::String::fromUTF8("\xc3\x97" "2")}, tap{"TAP"};
    LampButton play{theme, "PLAY", ""}, click{theme, "CLICK", ""};
    juce::TextButton confirm{"CONFIRM TEMPO"}, clear{"CLEAR"};

private:
    std::optional<AudioAsset> asset;
    FrameRange part{};
    std::vector<SampleTempo> candidates;
    std::optional<SamplePulse> pulse;
    std::optional<AssetTempo> draft;
    std::vector<double> taps;
    unsigned span{};
    bool clicking{}, started{};

    bool stored() const { return asset && asset->tempo; }
    double beat(const AssetTempo& value) const { return 60'000.0 * asset->metadata.rate / value.milli_bpm; }
    std::uint64_t inside(double frame) const {
        return static_cast<std::uint64_t>(std::llround(std::clamp(frame, 0.0, static_cast<double>(asset->metadata.frames - 1))));
    }
    // The longest run of bars that doubles and still ends inside the item.
    unsigned fitting_span(const AssetTempo& value) const {
        const auto room = (static_cast<double>(part.end) - static_cast<double>(value.first_beat)) / beat(value) + 0.02;
        auto count = value.beats_per_bar;
        while (count * 2 <= room && count < 256) count *= 2;
        return count <= room ? count : 1;
    }
    void edit(const AssetTempo& next) {
        if (asset && asset->tempo && *asset->tempo == next) draft.reset();
        else draft = next;
        refresh();
        if (started && clicking && sound.playing && sound.playing()) listen_now(true); // The click follows the change.
    }
    void forget() {
        draft.reset();
        taps.clear();
        span = 0;
        refresh();
    }
    void pick(std::size_t index) {
        if (index >= candidates.size()) return;
        const auto& chosen = candidates[index];
        span = 0;
        edit({static_cast<unsigned>(std::lround(chosen.bpm * 1000)), inside(static_cast<double>(chosen.first_bar)), chosen.beats_per_bar});
    }
    void set_bpm(double value) {
        if (!asset || !std::isfinite(value) || value * 1000 < min_tempo || value * 1000 > max_tempo) return refresh();
        const auto milli = static_cast<unsigned>(std::lround(value * 1000));
        auto next = tempo().value_or(AssetTempo{milli, part.start, 4});
        if (next.milli_bpm != milli || !tempo()) next.milli_bpm = milli, span = 0, edit(next);
        else refresh();
    }
    void typed() {
        const auto value = bpm.getText().replaceCharacter(',', '.').getDoubleValue();
        // The field rounds what it shows, so leaving it untouched changes nothing.
        if (const auto now = tempo(); now && std::abs(value - now->milli_bpm / 1000.0) < 0.006) return;
        if (value > 0) set_bpm(value);
    }
    void counted() {
        const auto count = static_cast<unsigned>(std::max(0, beats.getText().getIntValue()));
        if (!asset || count == 0) return;
        if (const auto now = marks()) {
            if (count != now->beats) set_marks(now->first, now->last, count);
        } else {
            set_marks(static_cast<double>(part.start), static_cast<double>(part.end), count);
        }
    }
    void set_marks(double first, double last, unsigned count) {
        const auto milli = std::lround(60'000.0 * asset->metadata.rate * count / (last - first));
        if (milli < static_cast<long>(min_tempo) || milli > static_cast<long>(max_tempo)) return refresh();
        span = count;
        edit({static_cast<unsigned>(milli), inside(first), tempo() ? tempo()->beats_per_bar : 4});
    }
    void scale(double times) {
        if (const auto now = tempo()) set_bpm(now->milli_bpm * times / 1000);
    }
    void listen(bool with_clicks) {
        const bool same = started && clicking == with_clicks && sound.playing && sound.playing();
        if (same) {
            sound.stop();
            started = false;
            show_playing();
        } else {
            listen_now(with_clicks);
        }
    }
    void listen_now(bool with_clicks) {
        if (!asset || !sound.play) return;
        clicking = with_clicks;
        started = sound.play(*asset, {part, with_clicks ? tempo() : std::nullopt});
        show_playing();
    }
};

} // namespace kj::ui
