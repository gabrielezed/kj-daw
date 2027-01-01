#pragma once

#include "../components/LampButton.hpp"

#include <kj/mix_comparison.hpp>

namespace kj::ui {

// VARIANT-004: two mixes side by side. A lamp shows which one is heard.
class CompareBar final : public juce::Component {
public:
    static constexpr int height = 38;
    explicit CompareBar(Theme& appearance) : theme(appearance),
        sides{std::make_unique<LampButton>(theme, "A", juce::String()), std::make_unique<LampButton>(theme, "B", juce::String())},
        match(theme, "LEVEL MATCH", "Lowers the louder one while you listen, because louder always sounds better. The mix does not change") {
        setTitle("Compare");
        for (std::size_t i = 0; i < sides.size(); ++i) {
            sides[i]->onClick = [this, i] { if (hear) hear(i); };
            addAndMakeVisible(*sides[i]);
        }
        match.setTitle("Level Match");
        match.onClick = [this] { if (set_match) set_match(!match.getToggleState()); };
        again.setTooltip("The song changed after these renders. Render both again.");
        again.onClick = [this] { if (render_again) render_again(); };
        use.onClick = [this] { if (keep) keep(); };
        close.setTooltip("Stop comparing and hear the song itself");
        close.onClick = [this] { if (finish) finish(); };
        for (juce::Component* each : std::array<juce::Component*, 4>{&match, &again, &use, &close}) addAndMakeVisible(each);
        for (juce::Component* each : std::array<juce::Component*, 6>{sides[0].get(), sides[1].get(), &match, &again, &use, &close}) {
            each->setWantsKeyboardFocus(false); // Space and T keep working after a click.
            each->setMouseClickGrabsKeyboardFocus(false);
        }
    }

    std::function<void(std::size_t)> hear;
    std::function<void(bool)> set_match;
    std::function<void()> render_again, keep, finish;

    void show(const ComparedMixes& mixes, std::size_t heard, bool matching, bool outdated, bool choosable = true) {
        const bool both = mixes[0].audio && mixes[1].audio;
        heading = both ? "COMPARE" : "KEPT";
        for (std::size_t i = 0; i < sides.size(); ++i) {
            const auto name = juce::String::fromUTF8(mixes[i].name.c_str());
            sides[i]->setName(name);
            sides[i]->setTitle("Hear " + name);
            sides[i]->setTooltip("Hear " + name + (both ? ". T changes between the two" : ""));
            sides[i]->setToggleState(i == heard, juce::dontSendNotification);
            sides[i]->setVisible(mixes[i].audio != nullptr);
        }
        match.setToggleState(matching, juce::dontSendNotification);
        info = "Loudness unknown";
        if (mixes[0].lufs && mixes[1].lufs) {
            const auto apart = *mixes[1].lufs - *mixes[0].lufs;
            info = std::abs(apart) < 0.05 ? juce::String("Equally loud")
                                          : juce::String::fromUTF8(mixes[apart > 0].name.c_str()) + " is " + juce::String(std::abs(apart), 1) + " LU louder";
        }
        if (outdated && both) info = "From before your last changes";
        if (!both) info = "Rendered then, so it needs no plug-ins";
        again.setButtonText(both ? "Render Again" : "Compare With Now");
        again.setTooltip(both ? "The song changed after these renders. Render again." : "Renders the song as it plays now and puts it beside this one");
        again.setVisible(outdated || !both);
        match.setVisible(both);
        use.setVisible(choosable);
        use.setButtonText("Use " + juce::String::fromUTF8(mixes[heard].name.c_str()));
        use.setTooltip("Stop comparing and go on with this one");
        resized();
        repaint();
    }
    const juce::String& loudness() const { return info; }

    void paint(juce::Graphics& g) override {
        const auto& p = theme.colors;
        g.fillAll(p.panel);
        g.setColour(p.accent);
        g.fillRect(0, 0, getWidth(), 2);
        text(g, heading, {10, 0, 74, getHeight()}, p.accent, 12, true);
        text(g, info, info_area, p.muted, 12, true);
    }
    void resized() override {
        auto area = getLocalBounds().reduced(0, 6).withTrimmedLeft(84).withTrimmedRight(6);
        const auto side = std::clamp((getWidth() - 560) / 3, 86, 170);
        for (auto& each : sides) if (each->isVisible()) each->setBounds(area.removeFromLeft(sides[0]->isVisible() ? side : side + 90).reduced(2, 0));
        close.setBounds(area.removeFromRight(64).reduced(2, 0));
        if (use.isVisible()) use.setBounds(area.removeFromRight(side + 10).reduced(2, 0));
        if (again.isVisible()) again.setBounds(area.removeFromRight(match.isVisible() ? 110 : 150).reduced(2, 0));
        if (match.isVisible()) match.setBounds(area.removeFromLeft(118).reduced(2, 0));
        info_area = area.reduced(8, 0);
    }

private:
    Theme& theme;
    std::array<std::unique_ptr<LampButton>, 2> sides;
    LampButton match;
    juce::TextButton again{"Render Again"}, use{"Use"}, close{"Close"};
    juce::String info, heading{"COMPARE"};
    juce::Rectangle<int> info_area;
};

} // namespace kj::ui
