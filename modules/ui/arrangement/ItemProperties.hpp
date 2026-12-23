#pragma once

#include "../core/WorkspaceState.hpp"
#include "../inspector/DeviceControl.hpp"

#include <array>

namespace kj::ui {

// AUDIO-002 item properties (F2): gain, mute, reverse, pitch, length, colour and fades of one audio region.
// Each change is one transaction; a knob drag commits once when released.
class ItemProperties final : public juce::Component {
    WorkspaceState& state;
    Theme& theme;
    AudioRegionId region;

public:
    static constexpr std::array<std::uint32_t, 9> colours{0, 0xd9534f, 0xe59a50, 0xd8c34a, 0x5cb85c, 0x1eb69e, 0x438ede, 0xab80df, 0x8a8f94};

    ItemProperties(WorkspaceState& workspace, Theme& appearance, AudioRegionId id)
        : state(workspace), theme(appearance), region(id) {
        setTitle("Item properties");
        const auto knob = [this](const ParameterDescriptor& descriptor, auto apply) {
            auto control = make_device_control(descriptor, theme, 76, [] {}, [apply](const ParameterValue& value, bool) {
                apply(std::get<double>(value));
            });
            control.component->setTitle(juce::String(std::string(descriptor.label)));
            static_cast<juce::Slider&>(*control.component).setTooltip(juce::String(std::string(descriptor.description)));
            addAndMakeVisible(*control.component);
            return control;
        };
        gain_knob = knob(gain_descriptor, [this](double value) { apply_gain(value); });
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
        load();
        setSize(444, 344);
    }

    std::function<void(const juce::String&)> report;

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, title, {12, 8, getWidth() - 24, 20}, theme.colors.ink, 14, true);
        text(g, "Colour", {12, 240, 60, 22}, theme.colors.muted, 12);
        text(g, "Fade in", {12, 274, 60, 22}, theme.colors.muted, 12);
        text(g, "ms", {132, 274, 30, 22}, theme.colors.muted, 12);
        text(g, "Fade out", {174, 274, 60, 22}, theme.colors.muted, 12);
        text(g, "ms", {298, 274, 30, 22}, theme.colors.muted, 12);
        text(g, detail, {12, 306, getWidth() - 24, 30}, theme.colors.muted, 11);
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
        panels.panels = {{{12, 36, 200, 192}, "Level"}, {{220, 36, 212, 192}, "Pitch & Time"}};
        gain_knob.component->setBounds(22, 90, 84, 92);
        mute.setBounds(110, 90, 44, 66);
        reverse.setBounds(158, 90, 44, 66);
        pitch_knob.component->setBounds(226, 90, 78, 92);
        length_knob.component->setBounds(304, 90, 78, 92);
        tape.setBounds(384, 90, 42, 66);
        fit.setBounds(304, 192, 118, 24);
        for (std::size_t i = 0; i < swatches.size(); ++i)
            swatches[i].setBounds(72 + static_cast<int>(i) * 26, 240, 22, 22);
        fade_in.setBounds(72, 274, 58, 22);
        fade_out.setBounds(238, 274, 58, 22);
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
        for (std::size_t i = 0; i < colours.size(); ++i)
            swatches[i].setToggleState(colours[i] == item->colour, juce::dontSendNotification);
        detail = "Length " + juce::String(milliseconds(played_frames(*item)) / 1000.0, 3) + " s  /  source offset " +
                 juce::String(milliseconds(item->offset) / 1000.0, 3) + " s";
        repaint();
    }
    juce::Slider& gain() { return static_cast<juce::Slider&>(*gain_knob.component); }
    juce::Slider& pitch() { return static_cast<juce::Slider&>(*pitch_knob.component); }
    juce::Slider& length() { return static_cast<juce::Slider&>(*length_knob.component); }
    LedToggle mute{theme}, reverse{theme}, tape{theme};
    juce::TextButton fit{"FIT TO BARS"};
    juce::TextEditor fade_in, fade_out;

private:
    static constexpr ParameterDescriptor gain_descriptor{"gain", "Item gain", "dB", ParameterKind::continuous, -60, max_gain / 100.0, 0.1, 0.0,
        {}, {}, {}, "Level of this item"};
    static constexpr ParameterDescriptor pitch_descriptor{"pitch", "Item pitch", "st", ParameterKind::continuous, -max_region_pitch / 100.0,
        max_region_pitch / 100.0, 0.01, 0.0, {}, {}, {}, "Pitch in semitones. The length stays the same unless Tape is on"};
    static constexpr ParameterDescriptor length_descriptor{"length", "Item length", "%", ParameterKind::continuous, min_stretch / 10'000.0,
        max_stretch / 10'000.0, 0.01, 100.0, {}, {}, {}, "Length as a share of the original. The pitch stays the same unless Tape is on",
        {}, {}, true, ParameterScale::logarithmic};
    ControlPanels panels{theme};
    DeviceControl gain_knob, pitch_knob, length_knob;
    unsigned rate{48000};
    juce::String title, detail;
    std::array<juce::TextButton, colours.size()> swatches;

    double milliseconds(std::uint64_t frames) const { return static_cast<double>(frames) * 1000.0 / rate; }
    std::uint64_t frames(const juce::TextEditor& field) const {
        return static_cast<std::uint64_t>(std::llround(std::max(0.0, field.getText().getDoubleValue()) * rate / 1000.0));
    }
    void commit(const Command& command) {
        try {
            state.commit(std::span(&command, 1), state.view.revision);
        } catch (const std::exception& e) {
            if (report) report(e.what());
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
        const auto value = decibels <= -60.0 ? silent_gain : static_cast<int>(std::lround(decibels * 100.0));
        properties(value, item->muted, item->reversed, item->colour);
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
