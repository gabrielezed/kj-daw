#pragma once

#include "DeviceControl.hpp"

namespace kj::ui {

// The sidechain of an effect: the channel that drives its detector and where that channel is tapped.
class KeyPanel final : public juce::Component {
public:
    struct Source { std::uint64_t id; juce::String name; };
    static constexpr int height = 74;

    KeyPanel(Theme& appearance, std::function<void(InsertKey)> commit) : theme(appearance), write(std::move(commit)),
        pre(appearance, "PRE", "Pre: listens before the source's fader and mute, so a muted track still drives the effect"),
        post(appearance, "POST", "Post: listens after the source's fader and mute") {
        source.setTitle("Sidechain source");
        source.setTooltip("Track or group that drives this effect. Off listens to the effect's own input.");
        source.onChange = [this] {
            const auto index = static_cast<std::size_t>(source.getSelectedItemIndex());
            if (index <= sources.size()) write({index ? sources[index - 1].id : 0, index != 0 && key.pre});
        };
        pre.onClick = [this] { write({key.channel, true}); };
        post.onClick = [this] { write({key.channel, false}); };
        for (auto* child : std::initializer_list<juce::Component*>{&source, &pre, &post}) addAndMakeVisible(child);
    }

    void show(std::vector<Source> available, InsertKey value) {
        sources = std::move(available);
        key = value;
        source.clear(juce::dontSendNotification);
        source.addItem("Off", 1);
        for (std::size_t i = 0; i < sources.size(); ++i) source.addItem(sources[i].name, static_cast<int>(i) + 2);
        const auto chosen = std::ranges::find(sources, key.channel, &Source::id);
        source.setSelectedItemIndex(chosen == sources.end() ? 0 : static_cast<int>(chosen - sources.begin()) + 1,
                                    juce::dontSendNotification);
        for (auto* button : {&pre, &post}) button->setEnabled(key.channel != 0);
        pre.setToggleState(key.channel && key.pre, juce::dontSendNotification);
        post.setToggleState(key.channel && !key.pre, juce::dontSendNotification);
    }

    void resized() override {
        auto area = getLocalBounds().withTrimmedTop(ControlPanels::header).reduced(12, 11);
        post.setBounds(area.removeFromRight(62));
        area.removeFromRight(4);
        pre.setBounds(area.removeFromRight(62));
        area.removeFromRight(10);
        source.setBounds(area);
    }

private:
    // One position of the switch, with its lamp.
    struct Position final : juce::Button {
        Position(Theme& appearance, const juce::String& label, const juce::String& help) : Button(label), theme(appearance) {
            setTooltip(help);
            setWantsKeyboardFocus(true);
        }
        void paintButton(juce::Graphics& g, bool hover, bool) override {
            const auto area = getLocalBounds().toFloat().reduced(0.5f);
            const auto lit = getToggleState();
            g.setColour(theme.colors.panel.interpolatedWith(theme.colors.ink, hover && isEnabled() ? 0.18f : 0.08f));
            g.fillRoundedRectangle(area, 3.0f);
            g.setColour(hasKeyboardFocus(false) ? theme.colors.focus : theme.colors.line);
            g.drawRoundedRectangle(area, 3.0f, 1.0f);
            const auto lamp = juce::Rectangle<float>(7.0f, 7.0f).withCentre({area.getX() + 12.0f, area.getCentreY()});
            if (lit) {
                g.setColour(theme.colors.accent.withAlpha(0.3f));
                g.fillEllipse(lamp.expanded(3.0f));
            }
            g.setColour(lit ? theme.colors.accent.brighter(0.3f) : theme.colors.backdrop);
            g.fillEllipse(lamp);
            ui::text(g, getName(), getLocalBounds().withTrimmedLeft(21), isEnabled() ? theme.colors.ink : theme.colors.muted.withAlpha(0.5f),
                 11, true);
        }
        Theme& theme;
    };
    Theme& theme;
    std::function<void(InsertKey)> write;
    std::vector<Source> sources;
    InsertKey key;
    juce::ComboBox source;
    Position pre, post;
};

} // namespace kj::ui
