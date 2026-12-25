#pragma once

#include "../theme/Theme.hpp"
#include <kj/playback.hpp>

namespace kj::ui {

inline juce::String bpm_text(unsigned bpm) { return juce::String(bpm / 1000.0, bpm % 1000 ? 3 : 0) + " BPM"; }

// The tempo of a pattern loop as an LED display (ADR-087). The lamp is lit while the loop plays at the tempo of the song
// and changes colour with a tempo chosen for listening.
class LoopTempoReadout final : public juce::Slider {
public:
    explicit LoopTempoReadout(Theme& appearance) : Slider(RotaryVerticalDrag, NoTextBox), theme(appearance) {
        setTitle("Loop tempo");
        setRange(min_tempo / 1000.0, max_tempo / 1000.0);
        setMouseDragSensitivity(2000);
        setScrollWheelEnabled(false);
        setChangeNotificationOnlyOnRelease(true);
        setWantsKeyboardFocus(true);
        onValueChange = [this] { choose(static_cast<unsigned>(std::lround(getValue() * 1000))); };
    }

    // Receives milli-BPM, or zero to follow the song again.
    std::function<void(unsigned)> chosen;

    void show(const LoopTempo& tempo, bool active, bool available) {
        if (isMouseButtonDown() || (used == tempo && looping == active && available == enabled)) return;
        used = tempo;
        looping = active;
        enabled = available;
        setEnabled(active);
        setValue(used.milli_bpm / 1000.0, juce::dontSendNotification);
        constexpr std::array places{"at the playhead", "where the pattern is first used", "at the start of the project", "you chose"};
        setTooltip(juce::String("Tempo ") + places[static_cast<std::size_t>(used.source)] +
                   (active ? ". Drag or use the arrow keys to hear the loop at another tempo, double-click to follow the song. "
                             "The project does not change." : ". Loop Pattern plays at this tempo."));
        repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto& p = theme.colors;
        const auto area = getLocalBounds().toFloat().reduced(0.5f);
        const auto lit = looping ? used.source == LoopTempoSource::chosen ? p.focus : p.accent : p.muted.withAlpha(0.4f);
        g.setColour(p.backdrop);
        g.fillRoundedRectangle(area, 3.0f);
        g.setColour(hasKeyboardFocus(false) ? p.focus : p.line);
        g.drawRoundedRectangle(area, 3.0f, 1.0f);
        const auto lamp = juce::Rectangle<float>(6.0f, 6.0f).withCentre({area.getX() + 10.0f, area.getCentreY()});
        if (looping) {
            g.setColour(lit.withAlpha(0.3f));
            g.fillEllipse(lamp.expanded(2.5f));
        }
        g.setColour(lit);
        g.fillEllipse(lamp);
        if (enabled)
            ui::text(g, bpm_text(static_cast<unsigned>(std::lround(getValue() * 1000))), getLocalBounds().withTrimmedLeft(17).withTrimmedRight(3),
                     looping ? p.ink : p.muted, 11, true, juce::Justification::centred);
    }

    juce::String getTextFromValue(double value) override { return bpm_text(static_cast<unsigned>(std::lround(value * 1000))); }
    double snapValue(double value, DragMode mode) override { return mode == notDragging ? value : std::round(value); }
    void mouseDoubleClick(const juce::MouseEvent&) override { if (isEnabled()) choose(0); }
    bool keyPressed(const juce::KeyPress& key) override {
        const auto up = key.isKeyCode(juce::KeyPress::upKey);
        if (!isEnabled() || (!up && !key.isKeyCode(juce::KeyPress::downKey))) return false;
        setValue(std::round(getValue()) + (up ? 1 : -1), juce::sendNotificationSync);
        return true;
    }

private:
    void choose(unsigned milli_bpm) { if (chosen) chosen(milli_bpm); }
    Theme& theme;
    LoopTempo used{};
    bool looping{}, enabled{};
};

} // namespace kj::ui
