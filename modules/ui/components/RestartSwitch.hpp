#pragma once

#include "../theme/Theme.hpp"

namespace kj::ui {

class RestartSwitch final : public juce::TextButton {
    void paintButton(juce::Graphics& g, bool hover, bool down) override {
        const auto panel = getLocalBounds().toFloat().reduced(1.f);
        g.setColour(rgb(0x121619));
        g.fillRoundedRectangle(panel, 5.f);
        g.setColour(hasKeyboardFocus(true) || hover ? rgb(0xff9889) : rgb(0x555d60));
        g.drawRoundedRectangle(panel, 5.f, 1.f);
        const auto colour = getButtonText() == "Restarting" ? rgb(0xffc362) : rgb(0xff4942);
        const auto centre = panel.getCentreY();
        g.setColour(colour.withAlpha(0.25f));
        g.fillEllipse(6.f, centre - 7.f, 14.f, 14.f);
        g.setColour(colour);
        g.fillEllipse(9.f, centre - 4.f, 8.f, 8.f);
        g.setColour(juce::Colours::white.withAlpha(0.8f));
        g.fillEllipse(10.f, centre - 3.f, 3.f, 3.f);
        kj::ui::text(g, getButtonText(), getLocalBounds().withTrimmedLeft(19).translated(0, down ? 1 : 0),
             rgb(0xf1f3f5), 12, true, juce::Justification::centred);
    }
};

} // namespace kj::ui
