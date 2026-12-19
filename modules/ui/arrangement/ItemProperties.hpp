#pragma once

#include "../core/WorkspaceState.hpp"

#include <array>

namespace kj::ui {

// AUDIO-002 item properties (F2): gain, mute, reverse, colour and fade lengths of one audio region.
// Each change is one transaction; a gain drag commits once when released.
class ItemProperties final : public juce::Component {
public:
    static constexpr std::array<std::uint32_t, 9> colours{0, 0xd9534f, 0xe59a50, 0xd8c34a, 0x5cb85c, 0x1eb69e, 0x438ede, 0xab80df, 0x8a8f94};

    ItemProperties(WorkspaceState& workspace, Theme& appearance, AudioRegionId id)
        : state(workspace), theme(appearance), region(id) {
        setTitle("Item properties");
        gain.setTitle("Item gain in dB");
        gain.setRange(-60.0, max_gain / 100.0, 0.1);
        gain.setTextValueSuffix(" dB");
        gain.setTextBoxStyle(juce::Slider::TextBoxRight, false, 70, 22);
        gain.onDragEnd = [this] { apply_gain(); };
        gain.onValueChange = [this] { if (!gain.isMouseButtonDown()) apply_gain(); };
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
        for (auto* component : std::initializer_list<juce::Component*>{&gain, &mute, &reverse, &fade_in, &fade_out})
            addAndMakeVisible(component);
        load();
        setSize(320, 214);
    }

    std::function<void(const juce::String&)> report;

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, title, {12, 8, getWidth() - 24, 20}, theme.colors.ink, 14, true);
        text(g, "Gain", {12, 38, 60, 22}, theme.colors.muted, 12);
        text(g, "Colour", {12, 104, 60, 22}, theme.colors.muted, 12);
        text(g, "Fade in", {12, 140, 60, 22}, theme.colors.muted, 12);
        text(g, "Fade out", {164, 140, 60, 22}, theme.colors.muted, 12);
        text(g, "ms", {130, 140, 30, 22}, theme.colors.muted, 12);
        text(g, "ms", {284, 140, 30, 22}, theme.colors.muted, 12);
        text(g, detail, {12, 176, getWidth() - 24, 30}, theme.colors.muted, 11);
    }
    void resized() override {
        gain.setBounds(70, 38, getWidth() - 82, 22);
        mute.setBounds(70, 70, 90, 24);
        reverse.setBounds(164, 70, 110, 24);
        for (std::size_t i = 0; i < swatches.size(); ++i)
            swatches[i].setBounds(70 + static_cast<int>(i) * 26, 104, 22, 22);
        fade_in.setBounds(70, 140, 58, 22);
        fade_out.setBounds(224, 140, 58, 22);
    }

    // The controls follow the stored item, for example after undo.
    void load() {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        const auto* asset = find_asset(*state.view.project, item->asset);
        rate = asset ? asset->metadata.rate : 48000u;
        title = asset ? juce::String(asset->name) : juce::String("Audio item");
        gain.setValue(item->gain <= silent_gain ? -60.0 : item->gain / 100.0, juce::dontSendNotification);
        mute.setToggleState(item->muted, juce::dontSendNotification);
        reverse.setToggleState(item->reversed, juce::dontSendNotification);
        fade_in.setText(juce::String(milliseconds(item->fade_in), 1), false);
        fade_out.setText(juce::String(milliseconds(item->fade_out), 1), false);
        for (std::size_t i = 0; i < colours.size(); ++i)
            swatches[i].setToggleState(colours[i] == item->colour, juce::dontSendNotification);
        detail = "Length " + juce::String(milliseconds(item->frames) / 1000.0, 3) + " s  /  source offset " +
                 juce::String(milliseconds(item->offset) / 1000.0, 3) + " s";
        repaint();
    }
    juce::Slider gain{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ToggleButton mute{"Mute"}, reverse{"Reverse"};
    juce::TextEditor fade_in, fade_out;

private:
    WorkspaceState& state;
    Theme& theme;
    AudioRegionId region;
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
    void apply_gain() {
        const auto* item = find_region(*state.view.project, region);
        if (!item) return;
        const auto value = gain.getValue() <= -60.0 ? silent_gain : static_cast<int>(std::lround(gain.getValue() * 100.0));
        properties(value, item->muted, item->reversed, item->colour);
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
        const auto in = std::min(frames(fade_in), item->frames);
        const auto out = std::min(frames(fade_out), item->frames - in);
        if (in == item->fade_in && out == item->fade_out) return load();
        commit(SetRegionFades{region, in, out});
    }
};

} // namespace kj::ui
