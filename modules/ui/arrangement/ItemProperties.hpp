#pragma once

#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"
#include "../components/LampButton.hpp"
#include "../inspector/FitPanel.hpp"
#include "../inspector/TempoPanel.hpp"

#include <array>

namespace kj::ui {

// AUDIO-002 item properties (F2): gain, mute, reverse, pitch, length, colour and fades of one audio region, the tempo
// of its recording and advice about how it fits what plays under it (ADR-063).
// Each change is one transaction; a knob drag commits once when released. The gain is heard while it moves, and Escape
// takes it back.
class ItemProperties final : public juce::Component, private juce::Timer {
    WorkspaceState& state;
    Theme& theme;
    AudioRegionId region;
    ItemSound& sound;
    bool closed{};

public:
    static constexpr std::array<std::uint32_t, 9> colours{0, 0xd9534f, 0xe59a50, 0xd8c34a, 0x5cb85c, 0x1eb69e, 0x438ede, 0xab80df, 0x8a8f94};

    ItemProperties(WorkspaceState& workspace, Theme& appearance, AudioRegionId id, ItemSound& output)
        : state(workspace), theme(appearance), region(id), sound(output) {
        setTitle("Item properties");
        const auto knob = [this](const ParameterDescriptor& descriptor, auto apply, std::function<void(const ParameterValue*)> hear = {}) {
            auto control = make_device_control(descriptor, theme, 76, [] {}, [apply](const ParameterValue& value, bool) {
                apply(std::get<double>(value));
            }, std::move(hear));
            control.component->setTitle(juce::String(std::string(descriptor.label)));
            static_cast<juce::Slider&>(*control.component).setTooltip(juce::String(std::string(descriptor.description)));
            addAndMakeVisible(*control.component);
            return control;
        };
        gain_knob = knob(gain_descriptor, [this](double value) { apply_gain(value); }, [this](const ParameterValue* value) { hear_gain(value); });
        pitch_knob = knob(pitch_descriptor, [this](double value) { apply_pitch(value); });
        length_knob = knob(length_descriptor, [this](double value) { apply_length(value); });
        tape.setTitle("Tape: pitch and length move together");
        tape.setTooltip("On, pitch and length move together as on tape or in a sampler, with no stretching artifacts");
        tape.onClick = [this] { if (tape.getToggleState()) apply_pitch(pitch().getValue()); };
        fit.setTooltip("Stretches the item to the nearest whole number of bars at the same pitch");
        fit.onClick = [this] { fit_to_bars(); };
        for (auto* component : std::initializer_list<juce::Component*>{&panels, &tape, &fit}) addAndMakeVisible(component);
        panels.toBack();
        panels.setInterceptsMouseClicks(false, false);
        mute.onClick = [this] { apply_flags(); };
        reverse.onClick = [this] { apply_flags(); };
        for (std::size_t i = 0; i < colours.size(); ++i) {
            auto& swatch = swatches[i];
            swatch.setTitle(i == 0 ? "Track colour" : "Item colour " + juce::String(static_cast<int>(i)));
            swatch.setTooltip(swatch.getTitle());
            swatch.setButtonText(i == 0 ? "T" : "");
            if (i) swatch.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff000000u | colours[i]));
            swatch.onClick = [this, i] { apply_colour(colours[i]); };
            addAndMakeVisible(swatch);
        }
        snap.setInputRestrictions(8, "0123456789.");
        snap.onReturnKey = snap.onFocusLost = [this] { apply_snap(); };
        snap.setTitle("Snap point in milliseconds after the start");
        snap.setTooltip("The accent of this item, which lands on the grid when you move or copy it. 0 uses the start. You can also drag its mark on the waveform");
        addAndMakeVisible(snap);
        for (auto* field : {&fade_in, &fade_out}) {
            field->setInputRestrictions(8, "0123456789.");
            field->onReturnKey = [this] { apply_fades(); };
            field->onFocusLost = [this] { apply_fades(); };
        }
        fade_in.setTitle("Fade-in in milliseconds");
        fade_out.setTitle("Fade-out in milliseconds");
        for (auto* component : std::initializer_list<juce::Component*>{&mute, &reverse, &fade_in, &fade_out})
            addAndMakeVisible(component);
        if (const auto* item = find_region(*state.view.project, region))
            tape.setToggleState(item->pitch != 0 && item->stretch == tape_stretch(item->pitch), juce::dontSendNotification);
        wave.setTitle("Item waveform");
        readout.setFont(juce::FontOptions(12.0f));
        readout.setMinimumHorizontalScale(0.8f);
        analyze.setTitle("Analyze item");
        analyze.onClick = [this] {
            if (listener.busy()) listener.cancel();
            else if (listener.heard()) listener.clear();
            else listen();
        };
        for (int note = 60; note < 72; ++note) target.addItem(note_name(note).dropLastCharacters(1), note - 59);
        target.setTitle("Target key");
        target.setSelectedId(1, juce::dontSendNotification);
        scale.addItemList({"Major", "Minor"}, 1);
        scale.setTitle("Target scale");
        scale.setSelectedId(1, juce::dontSendNotification);
        match.setTooltip("Sets the pitch of this item so that it fits the chosen key, by at most six semitones");
        match.onClick = [this] { match_key(); };
        for (auto* component : std::initializer_list<juce::Component*>{&wave, &analyze, &readout, &target, &scale, &match}) addAndMakeVisible(component);
        tempo.commit = [this](const Command& command) { commit(command); };
        tempo.changed = [this] { show_tempo(); };
        advice.changed = [this] { show_clashes(); };
        advice.report = [this](const juce::String& message) { if (report) report(message); };
        advice.heard = [this](const FitReport& answer) {
            if (!listener.heard()) tempo.propose(answer.tempo.candidates, answer.tempo.pulse);
        };
        for (auto* component : std::initializer_list<juce::Component*>{&tempo, &advice}) addAndMakeVisible(component);
        wave.on_commit = [this](const ParameterDescriptor& mark, double place) {
            if (&mark == &snap_mark) snap_at(place);
            else if (wave.on_move) wave.on_move(mark, place);
        };
        wave.on_move = [this](const ParameterDescriptor& mark, double place) {
            if (!source || &mark == &snap_mark) return;
            const auto frame = place * static_cast<double>(source->metadata().frames);
            &mark == &first_mark ? tempo.move_first(frame) : tempo.move_last(frame);
        };
        wave.on_clash = [this](std::size_t index) { advice.go_to(index); };
        listener.changed = [this] {
            if (const auto& heard = listener.heard()) tempo.propose(heard->tempos, heard->pulse);
            show_heard();
        };
        listener.report = [this](const juce::String& message) { if (report) report(message); };
        load();
        setSize(900, 700);
        startTimerHz(8);
    }
    ~ItemProperties() override { close(); }

    // Leaves the workspace alone from here on. The box that holds this panel can outlive the workspace, because JUCE
    // deletes open boxes when the application ends.
    void close() {
        if (closed) return;
        closed = true;
        stopTimer();
        for (auto* field : {&fade_in, &fade_out, &snap}) field->onFocusLost = nullptr;
        listener.stop();
        advice.close();
        if (sound.level) sound.level(nullptr);
        if (sound.stop && sound.playing && sound.playing()) sound.stop();
    }

    std::function<void(const juce::String&)> report;

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, title, {12, 8, getWidth() - 396, 20}, theme.colors.ink, 14, true);
        text(g, "Colour", {12, 238, 60, 22}, theme.colors.muted, 12);
        text(g, "Fade in", {326, 238, 50, 22}, theme.colors.muted, 12);
        text(g, "ms", {438, 238, 24, 22}, theme.colors.muted, 12);
        text(g, "Fade out", {470, 238, 56, 22}, theme.colors.muted, 12);
        text(g, "ms", {588, 238, 24, 22}, theme.colors.muted, 12);
        text(g, "Snap point", {624, 238, 68, 22}, theme.colors.muted, 12);
        text(g, "ms", {756, 238, 24, 22}, theme.colors.muted, 12);
        text(g, detail, {getWidth() - 372, 8, 360, 20}, theme.colors.muted, 11, false, juce::Justification::centredRight);
    }
    void paintOverChildren(juce::Graphics& g) override {
        const auto caption = [&](const juce::Component& control, const juce::String& name) {
            text(g, name, {control.getX() - 6, control.getY() - 19, control.getWidth() + 12, 16}, theme.colors.muted, 12, false,
                 juce::Justification::centred);
        };
        caption(*gain_knob.component, "Gain");
        caption(mute, "Mute");
        caption(reverse, "Reverse");
        caption(*pitch_knob.component, "Pitch");
        caption(*length_knob.component, "Length");
        caption(tape, "Tape");
    }
    void resized() override {
        panels.setBounds(getLocalBounds());
        panels.panels = {{{12, 36, 200, 192}, "Level"}, {{220, 36, 212, 192}, "Pitch & Time"},
                         {{440, 36, getWidth() - 452, 192}, "Tempo"}, {{12, 268, getWidth() - 24, 224}, "Analysis"},
                         {{12, 500, getWidth() - 24, 188}, "Fit"}};
        tempo.setBounds(450, 66, getWidth() - 472, TempoPanel::height);
        advice.setBounds(20, 532, getWidth() - 40, FitPanel::height);
        analyze.setBounds(20, 300, 92, 24);
        readout.setBounds(118, 300, getWidth() - 418, 24);
        auto row = juce::Rectangle<int>(20, 300, getWidth() - 40, 24);
        match.setBounds(row.removeFromRight(100));
        scale.setBounds(row.removeFromRight(88).withTrimmedRight(6));
        target.setBounds(row.removeFromRight(76).withTrimmedRight(6));
        wave.setBounds(20, 330, getWidth() - 40, 154);
        gain_knob.component->setBounds(22, 90, 84, 92);
        mute.setBounds(110, 90, 44, 66);
        reverse.setBounds(158, 90, 44, 66);
        pitch_knob.component->setBounds(226, 90, 78, 92);
        length_knob.component->setBounds(304, 90, 78, 92);
        tape.setBounds(384, 90, 42, 66);
        fit.setBounds(304, 192, 118, 24);
        for (std::size_t i = 0; i < swatches.size(); ++i)
            swatches[i].setBounds(72 + static_cast<int>(i) * 26, 238, 22, 22);
        fade_in.setBounds(376, 238, 58, 22);
        fade_out.setBounds(526, 238, 58, 22);
        snap.setBounds(694, 238, 58, 22);
    }

    // The controls follow the stored item, for example after undo.
    void load() {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        const auto* asset = find_asset(*state.view.project, item->asset);
        rate = asset ? asset->metadata.rate : 48000u;
        title = asset ? juce::String(asset->name) : juce::String("Audio item");
        gain_knob.update(item->gain <= silent_gain ? -60.0 : item->gain / 100.0);
        pitch_knob.update(item->pitch / 100.0);
        length_knob.update(item->stretch / 10'000.0);
        mute.setToggleState(item->muted, juce::dontSendNotification);
        reverse.setToggleState(item->reversed, juce::dontSendNotification);
        fade_in.setText(juce::String(milliseconds(item->fade_in), 1), false);
        fade_out.setText(juce::String(milliseconds(item->fade_out), 1), false);
        snap.setText(juce::String(milliseconds(played_frames(item->snap, item->stretch)), 1), false);
        for (std::size_t i = 0; i < colours.size(); ++i)
            swatches[i].setToggleState(colours[i] == item->colour, juce::dontSendNotification);
        source = asset ? asset->content : nullptr;
        context = asset ? sample_context(*asset) : SampleContext{};
        if (source) {
            const auto total = static_cast<double>(asset->metadata.frames);
            wave.show_part(static_cast<double>(item->offset) / total, static_cast<double>(item->offset + item->frames) / total);
        }
        // Another take, part of the recording or confirmed tempo needs a new analysis. Pitch and length only change how
        // it reads.
        const Part now{item->asset, item->offset, item->frames, context.grid};
        if (heard_part != now) {
            heard_part = now;
            listener.clear();
        } else {
            show_heard();
        }
        tempo.show(asset, {item->offset, item->offset + item->frames});
        advice.follow();
        detail = "Length " + juce::String(milliseconds(played_frames(*item)) / 1000.0, 3) + " s  /  source offset " +
                 juce::String(milliseconds(item->offset) / 1000.0, 3) + " s";
        repaint();
    }
    TempoPanel tempo{theme, sound};
    FitPanel advice{state, theme, sound, region};
    SourceMarkers wave{theme};
    LampButton analyze{theme, "ANALYZE", "Finds the notes, likely key and tempo of this item as it plays. Click again to hide them"};
    juce::Label readout;
    juce::ComboBox target, scale;
    juce::TextButton match{"MATCH KEY"};
    bool listening() const noexcept { return listener.busy(); }
    const std::optional<SampleAnalysis>& heard() const noexcept { return listener.heard(); }

    juce::Slider& gain() { return static_cast<juce::Slider&>(*gain_knob.component); }
    juce::Slider& pitch() { return static_cast<juce::Slider&>(*pitch_knob.component); }
    juce::Slider& length() { return static_cast<juce::Slider&>(*length_knob.component); }
    LedToggle mute{theme}, reverse{theme}, tape{theme};
    juce::TextButton fit{"FIT TO BARS"};
    juce::TextEditor fade_in, fade_out, snap;

private:
    static constexpr ParameterDescriptor gain_descriptor{"gain", "Item gain", "dB", ParameterKind::continuous, -60, max_gain / 100.0, 0.1, 0.0,
        {}, {}, {}, "Level of this item"};
    static constexpr ParameterDescriptor pitch_descriptor{"pitch", "Item pitch", "st", ParameterKind::continuous, -max_region_pitch / 100.0,
        max_region_pitch / 100.0, 0.01, 0.0, {}, {}, {}, "Pitch in semitones. The length stays the same unless Tape is on"};
    static constexpr ParameterDescriptor length_descriptor{"length", "Item length", "%", ParameterKind::continuous, min_stretch / 10'000.0,
        max_stretch / 10'000.0, 0.01, 100.0, {}, {}, {}, "Length as a share of the original. The pitch stays the same unless Tape is on",
        {}, {}, true, ParameterScale::logarithmic};
    static constexpr ParameterDescriptor first_mark{"first-beat", "First beat", "", ParameterKind::continuous, 0, 1, 0, 0};
    static constexpr ParameterDescriptor last_mark{"last-beat", "Beats marked", "", ParameterKind::continuous, 0, 1, 0, 0};
    static constexpr ParameterDescriptor snap_mark{"snap-point", "Snap point", "", ParameterKind::continuous, 0, 1, 0, 0};
    ControlPanels panels{theme};
    DeviceControl gain_knob, pitch_knob, length_knob;
    unsigned rate{48000};
    juce::String title, detail;
    std::array<juce::TextButton, colours.size()> swatches;

    struct Part {
        AudioAssetId asset{};
        std::uint64_t offset{}, frames{};
        std::optional<SampleGrid> grid{};
        bool operator==(const Part&) const = default;
    };
    Part heard_part;
    std::shared_ptr<const AudioAssetContent> source;
    SampleContext context;
    SampleListener listener; // Last, so it stops before anything it refers to.

    void timerCallback() override {
        tempo.show_playing();
        advice.show_playing();
    }
    void show_tempo() {
        if (!source) return wave.show(source, {});
        const auto total = static_cast<double>(source->metadata().frames);
        std::vector<SourceMarkers::Marker> marks;
        if (const auto places = tempo.marks()) {
            marks = {{&first_mark, places->first / total}, {&last_mark, std::min(1.0, places->last / total)}};
            wave.show_beats(places->first / total, (places->last - places->first) / places->beats / total, tempo.tempo()->beats_per_bar);
        } else {
            wave.show_beats(0, 0, 4);
        }
        if (const auto* item = find_region(*state.view.project, region)) {
            const auto frame = item->reversed ? item->offset + item->frames - item->snap : item->offset + item->snap;
            marks.push_back({&snap_mark, static_cast<double>(frame) / total});
        }
        wave.show(source, std::move(marks));
    }
    // A place on the recording as the snap point. Before the item it means the start, and after it the last frame.
    void snap_at(double place) {
        const auto* item = find_region(*state.view.project, region);
        if (!item || !source) return;
        const auto frame = std::llround(place * static_cast<double>(source->metadata().frames));
        const auto inside = item->reversed ? static_cast<std::int64_t>(item->offset + item->frames) - frame : frame - static_cast<std::int64_t>(item->offset);
        set_snap(static_cast<std::uint64_t>(std::clamp<std::int64_t>(inside, 0, static_cast<std::int64_t>(item->frames) - 1)));
    }
    void apply_snap() {
        const auto* item = find_region(*state.view.project, region);
        // The field rounds to a tenth of a millisecond. Leaving it alone keeps the exact frame.
        if (!item || snap.getText() == juce::String(milliseconds(played_frames(item->snap, item->stretch)), 1)) return;
        set_snap(std::min(source_frames(frames(snap), item->stretch), item->frames - 1));
    }
    void set_snap(std::uint64_t frames_before) {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        if (item->snap == frames_before) return load();
        commit(SetRegionSnap{region, frames_before});
    }
    void show_clashes() {
        std::vector<std::pair<double, double>> places;
        if (source)
            for (const auto& clash : advice.clashes()) {
                const auto range = advice.source(clash);
                const auto total = static_cast<double>(source->metadata().frames);
                places.emplace_back(static_cast<double>(range.start) / total, static_cast<double>(range.end) / total);
            }
        wave.show_clashes(std::move(places), advice.answer().has_value());
    }

    // How the item changes the recording: semitones up and times faster.
    double shift() const {
        const auto* item = find_region(*state.view.project, region);
        return item ? item->pitch / 100.0 : 0;
    }
    double speed() const {
        const auto* item = find_region(*state.view.project, region);
        return item ? static_cast<double>(unit_stretch) / item->stretch : 1;
    }
    void listen() {
        const auto* item = find_region(*state.view.project, region);
        if (item && source) listener.analyze(source, {item->offset, item->offset + item->frames}, context);
    }
    void show_heard() {
        readout.setColour(juce::Label::textColourId, theme.colors.ink);
        readout.setText(listener.busy() ? juce::String("Listening to the item...")
                            : listener.heard() ? describe_analysis(*listener.heard(), shift(), speed())
                                               : juce::String("Find the notes, key and tempo of this item"),
                        juce::dontSendNotification);
        analyze.setName(listener.busy() ? "CANCEL" : "ANALYZE");
        analyze.setToggleState(listener.heard().has_value(), juce::dontSendNotification);
        analyze.setEnabled(source != nullptr);
        match.setEnabled(listener.heard() && !listener.heard()->keys.candidates.empty());
        if (source) show_analysis(wave, listener.heard(), source->metadata().frames, shift());
        repaint();
    }
    void match_key() {
        const auto& result = listener.heard();
        if (!result) return;
        const auto move = suggest_transposition(result->keys, target.getSelectedId() - 1,
                                                scale.getSelectedId() == 2 ? SampleScale::minor : SampleScale::major);
        if (move) apply_pitch(move->semitones + std::round(move->cents) / 100);
    }

    double milliseconds(std::uint64_t frames) const { return static_cast<double>(frames) * 1000.0 / rate; }
    std::uint64_t frames(const juce::TextEditor& field) const {
        return static_cast<std::uint64_t>(std::llround(std::max(0.0, field.getText().getDoubleValue()) * rate / 1000.0));
    }
    void commit(const Command& command) {
        try {
            state.commit(std::span(&command, 1), state.view.revision);
        } catch (const std::exception& e) {
            if (report) report(error_text(e));
        }
        load();
    }
    void properties(int new_gain, bool muted, bool reversed, std::uint32_t colour) {
        const auto* item = find_region(*state.view.project, region);
        if (!item || (item->gain == new_gain && item->muted == muted && item->reversed == reversed && item->colour == colour)) return;
        commit(SetRegionProperties{region, new_gain, muted, reversed, colour});
    }
    void apply_gain(double decibels) {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        properties(centi_decibels(decibels), item->muted, item->reversed, item->colour);
        // The preview holds until the committed gain plays. A rejected commit returns to the stored one.
        if (sound.level) sound.level(nullptr);
    }
    void hear_gain(const ParameterValue* value) {
        const auto* item = find_region(*state.view.project, region);
        if (value && item && sound.level) {
            const Command change = SetRegionProperties{region, centi_decibels(std::get<double>(*value)), item->muted, item->reversed, item->colour};
            sound.level(&change);
        } else if (!value) {
            if (sound.level) sound.level(nullptr);
            load();
        }
    }
    static int centi_decibels(double decibels) {
        return decibels <= -60.0 ? silent_gain : static_cast<int>(std::lround(decibels * 100.0));
    }
    void time_pitch(std::uint32_t stretch, int cents) {
        const auto* item = find_region(*state.view.project, region);
        if (item && (item->stretch != stretch || item->pitch != cents)) commit(SetRegionTimePitch{region, stretch, cents});
    }
    void apply_pitch(double semitones) {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        const auto cents = static_cast<int>(std::lround(semitones * 100.0));
        time_pitch(tape.getToggleState() ? tape_stretch(cents) : item->stretch, cents);
    }
    void apply_length(double percent) {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        const auto stretch = std::clamp(static_cast<std::uint32_t>(std::lround(percent * 10'000.0)), min_stretch, max_stretch);
        const auto cents = static_cast<int>(std::lround(-1200.0 * std::log2(static_cast<double>(stretch) / unit_stretch)));
        time_pitch(stretch, tape.getToggleState() ? cents : item->pitch);
    }
    // Loops rarely last a whole number of bars at the project's tempo; this makes them do so.
    void fit_to_bars() {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        const auto& project = *state.view.project;
        const TempoIndex clock(project.tempos, rate);
        const auto start = clock.frame(item->start).value;
        // Bars are counted from the item's own start, so an item off the grid keeps its place.
        const MeterIndex meter(project.meters);
        const auto first = meter.position(item->start).bar;
        const auto bar = meter.tick(first + 1, 1, 0).value - meter.tick(first, 1, 0).value;
        const auto played = clock.tick({start + played_frames(*item)}).value - item->start.value;
        const auto bars = std::max<std::int64_t>(1, (played + bar / 2) / bar);
        const auto target = clock.frame({item->start.value + bars * bar}).value - start;
        const auto stretch = std::llround(static_cast<double>(target) * unit_stretch / static_cast<double>(item->frames));
        if (stretch < min_stretch || stretch > max_stretch) {
            if (report) report("Fitting this item to whole bars needs a length outside 25% to 400%.");
            return;
        }
        apply_length(static_cast<double>(stretch) / 10'000.0);
    }
    void apply_flags() {
        const auto* item = find_region(*state.view.project, region);
        if (item) properties(item->gain, mute.getToggleState(), reverse.getToggleState(), item->colour);
    }
    void apply_colour(std::uint32_t colour) {
        const auto* item = find_region(*state.view.project, region);
        if (item) properties(item->gain, item->muted, item->reversed, colour);
    }
    void apply_fades() {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        const auto in = std::min(frames(fade_in), played_frames(*item));
        const auto out = std::min(frames(fade_out), played_frames(*item) - in);
        if (in == item->fade_in && out == item->fade_out) return load();
        commit(SetRegionFades{region, in, out});
    }
};

} // namespace kj::ui
