#pragma once

#include "../theme/Mark.hpp"

#include <cmath>
#include <functional>

namespace kj::ui {

// One step of opening KJ or a project. Without a total the length of the step is unknown.
struct LoadStep {
    juce::String text;
    int done{}, total{};
};

// A row of LED segments. Finished parts stay lit and a light runs over the part in progress, so a slow step
// still shows that KJ is responding.
class ProgressLeds final : public juce::Component, private juce::Timer {
public:
    ProgressLeds() {
        setInterceptsMouseClicks(false, false);
        startTimerHz(24);
    }
    Palette colors{palette(true)};
    void set(const LoadStep& step) {
        const auto total = static_cast<float>(std::max(step.total, 1));
        from = step.total ? static_cast<float>(step.done) / total : 0.0f;
        to = step.total ? static_cast<float>(step.done + 1) / total : 1.0f;
        repaint();
    }
    void paint(juce::Graphics& g) override {
        constexpr float pitch = 9.0f;
        const auto count = std::max(1, static_cast<int>((static_cast<float>(getWidth()) + 2.0f) / pitch));
        const auto width = (static_cast<float>(getWidth()) + 2.0f) / static_cast<float>(count);
        const auto light = from + (to - from) * phase;
        for (int i = 0; i < count; ++i) {
            const auto position = (static_cast<float>(i) + 0.5f) / static_cast<float>(count);
            const auto distance = std::abs(position - light) * static_cast<float>(count);
            const auto glow = position < from ? 1.0f : position < to ? std::max(0.0f, 1.0f - distance / 5.0f) : 0.0f;
            g.setColour(colors.grid.interpolatedWith(colors.accent, glow));
            g.fillRoundedRectangle(static_cast<float>(i) * width, 0, width - 2.0f, static_cast<float>(getHeight()), 1.0f);
        }
    }

private:
    float from{}, to{1.0f}, phase{};
    void timerCallback() override {
        phase += 1.0f / 36.0f;
        if (phase > 1.0f) phase = 0.0f;
        repaint();
    }
};

// The startup window. The composition root shows it before it builds the workspace and removes it once the main
// window can be used or has a question to ask.
class Splash final : public juce::Component {
public:
    explicit Splash(juce::String product_version) : version("Version " + std::move(product_version)) {
        setTitle("KJ is starting");
        setOpaque(true);
        addAndMakeVisible(leds);
        setSize(680, 400);
        set({"Starting KJ"});
    }
    // Runs `ready` after the first frame is on screen, or shortly after when the system does not paint the window.
    void show(std::function<void()> ready) {
        after_paint = std::move(ready);
        setName("KJ");
        addToDesktop(juce::ComponentPeer::windowAppearsOnTaskbar | juce::ComponentPeer::windowHasDropShadow);
        centreWithSize(getWidth(), getHeight());
        setVisible(true);
        toFront(true);
        juce::Timer::callAfterDelay(200, [guard = SafePointer<Splash>(this)] { if (guard) guard->release(); });
    }
    void set(const LoadStep& step) {
        text_line = step.text;
        setDescription(step.text);
        leds.set(step);
        repaint(footer());
    }
    void resized() override { leds.setBounds(margin, getHeight() - 40, getWidth() - 2 * margin, 6); }
    void paint(juce::Graphics& g) override {
        const auto& p = leds.colors;
        const auto bounds = getLocalBounds();
        g.setGradientFill(juce::ColourGradient(p.panel, 0, 0, p.backdrop, 0, static_cast<float>(getHeight()), false));
        g.fillRect(bounds);
        draw_waveform(g);
        draw_mark(g, {static_cast<float>(margin), 48, 150, 100}, p.ink, p.accent);
        text(g, "DIGITAL AUDIO WORKSTATION", {margin, 164, 300, 20}, p.muted, 12, true);
        auto line = footer();
        text(g, version, line.removeFromRight(170), p.muted, 12, false, juce::Justification::centredRight);
        text(g, text_line, line, p.ink, 13);
        g.setColour(p.line);
        g.drawRect(bounds);
        if (after_paint) juce::MessageManager::callAsync([guard = SafePointer<Splash>(this)] {
            if (guard) guard->release();
        });
    }

private:
    static constexpr int margin = 44;
    ProgressLeds leds;
    juce::String version, text_line;
    std::function<void()> after_paint;

    juce::Rectangle<int> footer() const { return {margin, getHeight() - 74, getWidth() - 2 * margin, 24}; }
    void release() {
        if (auto next = std::exchange(after_paint, nullptr)) next();
    }
    // Decorative audio item in the track colours, fading in behind the mark.
    void draw_waveform(juce::Graphics& g) const {
        constexpr int bars = 72;
        const auto middle = 176.0f;
        for (int i = 0; i < bars; ++i) {
            const auto x = static_cast<float>(i) / static_cast<float>(bars - 1);
            const auto envelope = 0.18f + 0.82f * std::pow(std::sin(x * 2.75f + 0.12f), 2.0f);
            const auto detail = 0.45f + 0.55f * std::abs(std::sin(x * 41.0f) * std::cos(x * 17.0f + 0.6f));
            const auto height = 118.0f * envelope * detail;
            const auto colour = x < 0.5f ? track_colour(2).interpolatedWith(track_colour(1), x * 2.0f)
                                         : track_colour(1).interpolatedWith(track_colour(3), x * 2.0f - 1.0f);
            g.setColour(colour.withAlpha(0.85f * juce::jlimit(0.0f, 1.0f, x * 1.6f)));
            const auto left = 244.0f + x * static_cast<float>(getWidth() - 244 - 8);
            g.fillRoundedRectangle(left, middle - height, 3.5f, height * 2.0f, 1.7f);
        }
    }
};

// The same progress inside the main window. It covers the workspace and is modal, so nothing can edit or play a
// project that is still opening.
class OpeningPanel final : public juce::Component {
public:
    explicit OpeningPanel(const Palette& theme) : colors(theme) {
        setTitle("Opening project");
        setWantsKeyboardFocus(true);
        leds.colors = colors;
        addAndMakeVisible(leds);
    }
    void set(const LoadStep& step) {
        text_line = step.text;
        setDescription(step.text);
        leds.set(step);
        repaint();
    }
    void resized() override { leds.setBounds(card().reduced(24, 0).removeFromBottom(30).withHeight(6)); }
    void paint(juce::Graphics& g) override {
        g.fillAll(colors.backdrop.withAlpha(0.72f));
        const auto area = card();
        g.setColour(colors.panel);
        g.fillRoundedRectangle(area.toFloat(), 6.0f);
        g.setColour(colors.line);
        g.drawRoundedRectangle(area.toFloat().reduced(0.5f), 6.0f, 1.0f);
        auto row = area.reduced(24, 0).withTrimmedTop(24).withHeight(34);
        draw_mark(g, row.removeFromLeft(51).toFloat(), colors.ink, colors.accent);
        row.removeFromLeft(18);
        text(g, text_line, row, colors.ink, 14);
    }
    bool keyPressed(const juce::KeyPress&) override { return true; }

private:
    Palette colors;
    ProgressLeds leds;
    juce::String text_line;
    juce::Rectangle<int> card() const {
        return getLocalBounds().withSizeKeepingCentre(std::min(460, getWidth() - 40), 108);
    }
};

} // namespace kj::ui
