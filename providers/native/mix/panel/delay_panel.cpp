#include "delay_panel.hpp"

#include "components/LampButton.hpp"
#include "panel/level_screens.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

namespace kj::native {
namespace {
using ui::ControlLook;

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }

// A picture of the repeats: dry hit at the start, then the left and right echoes over time, decaying with Feedback
// and shaped by Ping-Pong, Width, Tone and Modulation.
class RepeatScreen final : public juce::Component {
public:
    explicit RepeatScreen(ui::Theme& appearance) : theme(appearance) { setTitle("Delay repeats"); setInterceptsMouseClicks(false, false); }

    void show(const DeviceState& state) {
        values_ = state;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        well(g, theme, area);
        auto view = area.reduced(8.f, 4.f);
        const auto header = view.removeFromTop(16.f).toNearestInt();
        const auto footer = view.removeFromBottom(16.f).toNearestInt();
        // Read the controls as the display shows them.
        const auto value = [&](std::string_view id, double fallback) {
            const auto* found = device_value(values_, id);
            return found ? number(*found) : fallback;
        };
        const auto left_choice = static_cast<int>(std::lround(value("sync", 0)));
        const auto right_choice = static_cast<int>(std::lround(value("sync-right", 0)));
        const auto linked = value("link", 1) > .5;
        const auto left_ms = left_choice > 0 ? note_milliseconds(left_choice) : value("time", 251.);
        const auto right_ms = linked ? left_ms : (right_choice > 0 ? note_milliseconds(right_choice) : value("time-right", 251.));
        const auto feedback = std::clamp(value("feedback", 24.) / 100., 0., .95);
        const auto wet = std::clamp(value("mix", 25.) / 100., 0., 1.);
        const auto ping = value("ping-pong", 0) > .5;
        const auto width = std::clamp(value("width", 100.) / 100., 0., 2.);
        const auto low_cut = value("low-cut", 20.), high_cut = value("high-cut", 20000.);
        const auto depth = value("mod-depth", 0.), mod_rate = value("mod-rate", .5);
        const auto saturation = value("saturation", 0.) / 100., ducking = value("ducking", 0.) / 100.;
        const auto span_ms = std::max({left_ms, right_ms, 1.}) * 5.2;
        const auto x_of = [&](double ms) {
            return view.getX() + view.getWidth() * static_cast<float>(std::clamp(ms / span_ms, 0., 1.));
        };
        const auto top = view.getY() + 3, middle = view.getCentreY(), bottom = view.getBottom() - 3;
        // Time grid.
        const auto step = span_ms > 2'000 ? 500. : span_ms > 800 ? 200. : span_ms > 300 ? 100. : 50.;
        for (double ms = step; ms < span_ms; ms += step) {
            const auto x = x_of(ms);
            g.setColour(theme.colors.grid);
            g.drawVerticalLine(juce::roundToInt(x), top, bottom);
            constexpr int label_width = 42;
            auto label_x = juce::roundToInt(x) + 2;
            if (label_x + label_width > juce::roundToInt(view.getRight()))
                label_x = juce::roundToInt(view.getRight()) - label_width;
            ui::text(g, ms >= 1000 ? juce::String(ms / 1000., 1) + " s" : juce::String(juce::roundToInt(ms)) + " ms",
                     {label_x, footer.getY() + 1, label_width, 14}, theme.colors.muted, 9,
                     false, label_x != juce::roundToInt(x) + 2 ? juce::Justification::centredRight : juce::Justification::centredLeft);
        }
        g.setColour(theme.colors.line);
        g.drawHorizontalLine(juce::roundToInt(middle), static_cast<int>(view.getX()), static_cast<int>(view.getRight()));
        // Modulation movement shown behind the taps.
        if (depth > 1e-6) {
            juce::Path wave;
            const auto amplitude = std::min((bottom - top) * .18f,
                static_cast<float>(depth / std::max(1., span_ms)) * view.getWidth() * 8.f + 4.f);
            for (int x = 0; x <= static_cast<int>(view.getWidth()); ++x) {
                const auto time = span_ms * x / std::max(1.f, view.getWidth());
                const auto y = middle - amplitude * static_cast<float>(std::sin(2 * std::numbers::pi * mod_rate * time / 1000.));
                if (x == 0) wave.startNewSubPath(view.getX() + static_cast<float>(x), y);
                else wave.lineTo(view.getX() + static_cast<float>(x), y);
            }
            g.setColour(theme.colors.focus.withAlpha(.35f));
            g.strokePath(wave, juce::PathStrokeType(1.2f));
        }
        // Dry hit.
        g.setColour(theme.colors.muted);
        g.drawVerticalLine(juce::roundToInt(view.getX() + 1), top, bottom);
        ui::text(g, "Dry", {static_cast<int>(view.getX()) + 4, juce::roundToInt(top), 34, 12}, theme.colors.muted, 9.5f);
        // Repeats, up to twelve.
        for (int n = 1; n <= 12; ++n) {
            const auto left_t = n * left_ms, right_t = n * right_ms;
            if (std::min(left_t, right_t) > span_ms) break;
            const auto decay = std::pow(feedback, static_cast<double>(n - 1));
            if (n > 1 && decay < .004) break;
            const auto low_keep = 1. / (1. + std::pow(80. / std::max(low_cut, 20.), 2) * .2);
            const auto high_keep = 1. / (1. + std::pow(std::min(high_cut, 20000.) / 4000., 2) * .1);
            const auto tone = std::clamp(static_cast<float>(low_keep * high_keep), .25f, 1.f);
            const auto height = std::max(2.f, static_cast<float>(wet * decay * tone) * (middle - top - 5));
            const auto sat = static_cast<float>(1. / (1. + saturation * .4 * (n - 1)));
            const auto duck = static_cast<float>(1. - ducking * .18 * std::min(n, 3));
            const auto amplitude = height * sat * std::max(.35f, duck);
            const auto draw = [&](double of_ms, bool left) {
                if (!left && ping && n % 2 == 1) return;
                if (left && ping && n % 2 == 0) return;
                const auto x = x_of(of_ms);
                const auto colour = left ? theme.colors.accent : theme.colors.focus;
                const auto h = amplitude * side_scale(width, left);
                juce::Rectangle<float> bar(x - 1.5f, left ? middle - h : middle, 3.f, std::max(h, .01f));
                if (h > .2f) {
                    g.setColour(colour.withAlpha(.25f));
                    g.fillRoundedRectangle(bar.expanded(2.f, 1.f), 2.f);
                    g.setColour(colour.withAlpha(.9f));
                    g.fillRoundedRectangle(bar, 1.2f);
                }
            };
            draw(left_t, true);
            draw(right_t, false);
        }
        // Labels and readout.
        ui::text(g, "LEFT " + (left_choice > 0 ? note_label(left_choice) : juce::String(left_ms, 0) + " ms"),
                 header, theme.colors.ink, 10.5f, true);
        ui::text(g, "RIGHT " + (linked ? juce::String("linked") : right_choice > 0 ? note_label(right_choice) : juce::String(right_ms, 0) + " ms"),
                 header, theme.colors.focus, 10.5f, true, juce::Justification::centredRight);
        ui::text(g, "Feedback " + juce::String(feedback * 100, 0) + "%  Wet " + juce::String(wet * 100, 0) + "%" +
                 (ping ? "  Ping-Pong" : "") + (low_cut > 20. ? "  Thin" : "") + (high_cut < 20000. ? "  Dark" : "") +
                 (depth > 0. ? "  Mod" : "") + (ducking > 0. ? "  Duck" : ""),
                 {header.getX(), header.getY(), header.getWidth() - 220, 16},
                 theme.colors.muted, 9.5f, false, juce::Justification::centred);
        g.setColour(theme.colors.accent);
        g.fillEllipse(static_cast<float>(footer.getX()), footer.getCentreY() - 3.f, 6, 6);
        ui::text(g, "Left", {footer.getX() + 9, footer.getY() + 1, 34, 14}, theme.colors.muted, 9.5f);
        g.setColour(theme.colors.focus);
        g.fillEllipse(static_cast<float>(footer.getX() + 44), footer.getCentreY() - 3.f, 6, 6);
        ui::text(g, "Right", {footer.getX() + 53, footer.getY() + 1, 38, 14}, theme.colors.muted, 9.5f);
        rim(g, theme, area);
    }

private:
    static float side_scale(double width, bool left) {
        if (width == 1.) return 1.f;
        const auto excess = static_cast<float>(std::max(0., width - 1.));
        const auto factor = left ? 1.f + excess * .5f : 1.f - excess * .25f;
        return std::max(.2f, factor * static_cast<float>(.4 + .6 * width));
    }
    static juce::String note_label(int choice) {
        static const std::array names{"Off", "1/32", "1/16 T", "1/16", "1/8 T", "1/16 D", "1/8", "1/4 T", "1/8 D",
                                      "1/4", "1/2 T", "1/4 D", "1/2"};
        return names[static_cast<std::size_t>(std::clamp(choice, 0, 12))];
    }
    static double note_milliseconds(int choice) {
        static constexpr double ticks[]{0, 120, 160, 240, 320, 360, 480, 640, 720, 960, 1280, 1440, 1920};
        return ticks[static_cast<std::size_t>(std::clamp(choice, 0, 12))] * 500. / 960.;
    }

    ui::Theme& theme;
    DeviceState values_;
};

class DelayPanel final : public ui::DevicePanel {
public:
    explicit DelayPanel(ui::DevicePanelHost owner)
        : host(std::move(owner)), theme(host.theme), frames(theme), screen(theme) {
        setTitle("Delay panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);
        frame(0, 0, width, second - gap, "Delay");
        captions.push_back({nullptr, "Time Mode", {width - 248, 2, 68, 22}});
        menu("time-mode", "Time Mode", {width - 176, 2, 166, 22});
        addAndMakeVisible(screen);
        screen.setBounds(8, 33, width - 16, 176);

        frame(0, second, 544, row, "Time");
        knob("time", "Time", 8, second);
        menu("sync", "Sync", {108, second + 55, 112, 24});
        knob("time-right", "Right Time", 236, second);
        menu("sync-right", "Right Sync", {336, second + 55, 118, 24});
        lamp("link", "Link", 462, second);

        frame(552, second, width - 552, row, "Stereo");
        knob("feedback", "Feedback", 560, second);
        knob("mix", "Mix", 650, second);
        knob("width", "Width", 740, second);
        lamp("ping-pong", "Ping-Pong", 832, second);

        frame(0, third, 300, row, "Tone");
        knob("low-cut", "Low Cut", 52, third);
        knob("high-cut", "High Cut", 142, third);

        frame(308, third, 300, row, "Movement");
        knob("mod-rate", "Mod Rate", 352, third);
        knob("mod-depth", "Mod Depth", 442, third);

        frame(616, third, width - 616, row, "Character");
        knob("saturation", "Saturation", 660, third);
        knob("ducking", "Ducking", 750, third);

        setSize(width, third + row);
        frames.setBounds(getLocalBounds());
    }

    void show(const DeviceState& next) override {
        state = next;
        screen.show(next);
        update();
    }
    void hear(std::string_view parameter, const ParameterValue& value) override {
        for (auto& item : state.parameters)
            if (item.id == parameter) item.value = value;
        screen.show(state);
        update();
    }
    void paintOverChildren(juce::Graphics& g) override {
        for (const auto& caption : captions)
            ui::text(g, caption.name, caption.area, theme.colors.muted.withMultipliedAlpha(caption.control ? caption.control->getAlpha() : 1.0f),
                     10.5f, false, juce::Justification::centred);
    }

private:
    static constexpr int width = 900, gap = 8, row = 122, second = 224, third = 354, cell = 90;
    struct Caption { juce::Component* control; juce::String name; juce::Rectangle<int> area; };
    struct Placed { const ParameterDescriptor* descriptor; juce::Component* control; };

    ui::DevicePanelHost host;
    ui::Theme& theme;
    ui::ControlPanels frames;
    RepeatScreen screen;
    DeviceState state;
    std::vector<Caption> captions;
    std::vector<Placed> placed;

    void frame(int x, int y, int w, int h, const juce::String& name) { frames.panels.push_back({{x, y, w, h}, name}); }
    juce::Component& place(std::string_view id, juce::Rectangle<int> area, ControlLook look = ControlLook::standard) {
        auto& made = host.control(id, look);
        addAndMakeVisible(made);
        made.setBounds(area);
        placed.push_back({&*std::ranges::find(host.provider.parameters, id, &ParameterDescriptor::id), &made});
        return made;
    }
    void knob(std::string_view id, const juce::String& name, int x, int y) {
        auto& made = place(id, {x + 3, y + 31, cell - 6, 70});
        captions.push_back({&made, name, {x, y + 103, cell, 14}});
    }
    void lamp(std::string_view id, const juce::String& name, int x, int y) {
        captions.push_back({&place(id, {x + 12, y + 46, 32, 28}), name, {x, y + 103, 56, 14}});
    }
    void menu(std::string_view id, const juce::String& name, juce::Rectangle<int> area) {
        captions.push_back({&place(id, area), name, area.translated(0, -16).withHeight(14)});
    }
    double value_of(std::string_view id) const {
        const auto* value = device_value(state, id);
        return value ? number(*value) : 0;
    }
    bool acts(const ParameterDescriptor& descriptor) const {
        return std::ranges::all_of(descriptor.active_when, [&](const ParameterCondition& condition) {
            const auto value = value_of(condition.parameter);
            return std::ranges::any_of(condition.values, [&](std::int32_t allowed) { return value == allowed; });
        });
    }
    void update() {
        for (const auto& item : placed) item.control->setAlpha(acts(*item.descriptor) ? 1.0f : 0.4f);
        repaint();
    }
};
} // namespace

std::unique_ptr<ui::DevicePanel> make_delay_panel(ui::DevicePanelHost host) { return std::make_unique<DelayPanel>(std::move(host)); }

} // namespace kj::native
