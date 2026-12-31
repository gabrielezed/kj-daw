#pragma once

#include "Arrangement.hpp"
#include "../components/CloseButton.hpp"

#include <kj/part_contents.hpp>

namespace kj::ui {

// VARIANT-002 (ADR-136): the versions of one place side by side, a card for each. It shows what the project holds and keeps
// nothing. Every button is one of the variants.* operations or the comparison.
class VariantTray final : public juce::Component {
public:
    static constexpr int height = 138, card_width = 196;
    VariantTray(Arrangement&, WorkspaceState&, Theme&);

    enum class Scope { part, track, section };
    void show(const VariantPlace&);
    void refresh(); // After a change of the project, of the chosen place or of what is heard.
    std::optional<VariantPlace> place_in(Scope) const;
    const std::optional<VariantPlace>& place() const { return shown; }
    std::function<void()> close;

    class Card final : public juce::Component, public juce::SettableTooltipClient {
    public:
        Card(VariantTray&, VariantId);
        const VariantId variant;
        juce::String name, words;
        juce::Colour colour;
        bool playing{}, heard{};
        PlayedMusic music;
        juce::TextButton compare{"Compare"}, rename{"Rename"}, away{"Put Away"};
        juce::PopupMenu colours() const;
        void paint(juce::Graphics&) override;
        void resized() override;
        void mouseMove(const juce::MouseEvent&) override;
        void mouseExit(const juce::MouseEvent&) override;
        void mouseUp(const juce::MouseEvent&) override;
        std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;

    private:
        juce::Rectangle<int> strip() const { return getLocalBounds().removeFromLeft(14); }
        VariantTray& tray;
        bool over{};
    };
    const std::vector<std::unique_ptr<Card>>& versions() const { return cards; }

    void paint(juce::Graphics&) override;
    void resized() override;
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    friend class Card;
    // One row of the pictures: a track that plays something here in one of the versions.
    struct Row { TrackId track; int lowest{127}, highest{}; };
    void read();
    juce::String heading() const;
    void run(const std::function<void()>&);

    Arrangement& arrangement;
    WorkspaceState& state;
    Theme& theme;
    LampButton part, track, section;
    juce::TextButton fresh{"New Variant"}, stored{"Put Away"};
    CloseButton shut;
    juce::Component strip;
    juce::Viewport view;
    std::vector<std::unique_ptr<Card>> cards;
    std::optional<VariantPlace> shown;
    std::shared_ptr<const Project> project; // What the cards were made from.
    std::vector<Row> rows;
    std::int64_t from{}, to{1};
};

} // namespace kj::ui
