#pragma once

#include "../theme/Theme.hpp"

namespace kj::ui {

// The switch of the instrument mode: a lamp, then the track that the computer keyboard plays and its lowest note.
class KeysLamp final : public juce::Button {
public:
    static constexpr int least_width = 62, full_width = 250;
    explicit KeysLamp(Theme& appearance) : Button("Keys"), theme(appearance) {
        setTitle("Instrument mode");
        // The part being edited keeps the focus.
        setWantsKeyboardFocus(false);
    }

    void show(bool lit, const juce::String& track, const juce::String& note) {
        const auto help = "Play the selected track with the computer keyboard, anywhere in KJ  (Ctrl+K)\n"
                          "Z to / and Q to P are notes, Page Up and Page Down change octave" +
                          (lit ? "\nPlaying " + (track.isEmpty() ? juce::String("nothing: the track has no instrument") : track + " from " + note)
                               : juce::String());
        if (lit == getToggleState() && track == target && note == lowest && getTooltip() == help) return;
        target = track;
        lowest = note;
        setToggleState(lit, juce::dontSendNotification);
        setTooltip(help);
        setDescription(help);
        repaint();
    }

    void paintButton(juce::Graphics& g, bool hover, bool) override {
        const auto& p = theme.colors;
        const auto lit = getToggleState();
        const auto area = getLocalBounds().toFloat().reduced(0.5f);
        g.setColour(p.panel.interpolatedWith(p.ink, hover ? 0.18f : 0.08f));
        g.fillRoundedRectangle(area, 3.0f);
        g.setColour(lit ? p.accent : p.line);
        g.drawRoundedRectangle(area, 3.0f, 1.0f);
        const auto lamp = juce::Rectangle<float>(8.0f, 8.0f).withCentre({area.getX() + 13.0f, area.getCentreY()});
        if (lit) {
            g.setColour(p.accent.withAlpha(0.3f));
            g.fillEllipse(lamp.expanded(3.5f));
        }
        g.setColour(lit ? p.accent.brighter(0.3f) : p.backdrop);
        g.fillEllipse(lamp);
        auto row = getLocalBounds().withTrimmedLeft(23);
        ui::text(g, "KEYS", row.removeFromLeft(38), p.ink, 11, true);
        if (row.getWidth() < 60) return;
        row = row.reduced(4, 4);
        g.setColour(p.well);
        g.fillRect(row);
        row = row.reduced(6, 0);
        if (!lit) {
            ui::text(g, "Ctrl+K", row, p.muted, 11);
            return;
        }
        if (row.getWidth() >= 80) ui::text(g, lowest, row.removeFromRight(28), p.accent, 11, true, juce::Justification::centredRight);
        ui::text(g, target.isEmpty() ? juce::String("No instrument") : target, row, target.isEmpty() ? p.muted : p.accent, 11, true);
    }

private:
    Theme& theme;
    juce::String target, lowest;
};

} // namespace kj::ui
