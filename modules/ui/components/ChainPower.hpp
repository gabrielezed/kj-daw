#pragma once

#include "../core/WorkspaceState.hpp"
#include "../theme/Theme.hpp"

namespace kj::ui {

// The lamp beside FX: lit while the chain plays, dark while the whole chain is bypassed (ADR-104).
struct ChainPower final : juce::Button {
    explicit ChainPower(Theme& appearance) : Button("Effects power"), theme(appearance) { setWantsKeyboardFocus(true); }
    void show(const juce::String& channel, const std::vector<Insert>& chain, bool bypass) {
        setVisible(!chain.empty() || bypass);
        setToggleState(!bypass, juce::dontSendNotification);
        setTitle((bypass ? "Turn on all effects of " : "Bypass all effects of ") + channel);
        setTooltip(getTitle() + ". Each effect keeps its own switch.");
    }
    void paintButton(juce::Graphics& g, bool hover, bool) override {
        const auto area = getLocalBounds().toFloat().reduced(0.5f);
        if (hover || hasKeyboardFocus(false)) {
            g.setColour(hasKeyboardFocus(false) ? theme.colors.focus : theme.colors.line);
            g.drawRoundedRectangle(area, 3.0f, 1.0f);
        }
        const auto lit = getToggleState();
        const auto lamp = juce::Rectangle<float>(8.0f, 8.0f).withCentre(area.getCentre());
        if (lit) {
            g.setColour(theme.colors.accent.withAlpha(0.3f));
            g.fillEllipse(lamp.expanded(2.5f));
        }
        g.setColour(lit ? theme.colors.accent.brighter(0.3f) : theme.colors.backdrop);
        g.fillEllipse(lamp);
        g.setColour(lit ? theme.colors.line : theme.colors.focus);
        g.drawEllipse(lamp.expanded(lit ? 0.0f : 1.0f), lit ? 1.0f : 1.6f);
    }
    Theme& theme;
};

// Opens a chain. Filled while an effect plays, plain without one, and struck through while the whole chain is bypassed.
struct ChainButton final : juce::TextButton {
    explicit ChainButton(Theme& appearance) : juce::TextButton("FX"), theme(appearance) {}
    void show(const std::vector<Insert>& chain, bool bypass) {
        setToggleState(!std::ranges::empty(sounding(chain, bypass)), juce::dontSendNotification);
        if (std::exchange(bypassed, bypass) != bypass) repaint();
    }
    void paintOverChildren(juce::Graphics& g) override {
        if (!bypassed) return;
        const auto width = std::min(static_cast<float>(getWidth()) - 6.0f,
                                    juce::GlyphArrangement::getStringWidth(theme.getTextButtonFont(*this, getHeight()), getButtonText()) + 6.0f);
        g.setColour(theme.colors.focus);
        g.fillRect(getLocalBounds().toFloat().withSizeKeepingCentre(width, 2.0f));
    }
    Theme& theme;
    bool bypassed{};
};

} // namespace kj::ui
