#include "modulation_panel.hpp"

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

double wave(double cycles, bool triangle) {
    const auto p = cycles - std::floor(cycles);
    if (!triangle) return std::sin(2 * std::numbers::pi * p);
    const auto t = std::fmod(p + .75, 1.);
    return 4. * std::abs(t - .5) - 1.;
}

// The LFO movement, its stereo phase and the moving delay positions, animated at the set rate.
class MovementScreen final : public juce::Component, private juce::Timer {
public:
    explicit MovementScreen(ui::Theme& appearance) : theme(appearance) {
        setTitle("Movement display");
        setInterceptsMouseClicks(false, false);
        startTimerHz(30);
    }
    void show(const DeviceState& next) {
        values_ = next;
        repaint();
    }
    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        well(g, theme, area);
        auto view = area.reduced(8.f, 4.f);
        const auto header = view.removeFromTop(16.f).toNearestInt();
        const auto footer = view.removeFromBottom(16.f).toNearestInt();
        const auto value = [&](std::string_view id, double fallback) {
            const auto* found = device_value(values_, id);
            return found ? number(*found) : fallback;
        };
        const auto chorus = std::lround(value("mode", 0)) == 0;
        const auto shape = std::lround(value("lfo-shape", 0)) != 0;
        const auto sync = static_cast<int>(std::lround(value("sync", 0)));
        const auto rate_hz = value("rate", .5);
        const auto depth = value("depth", 2.);
        const auto delay = value("delay", 6.);
        const auto feedback = value("feedback", 0.);
        const auto mix = value("mix", 50.);
        const auto stereo = value("stereo-phase", 90.);
        const auto low_cut = value("low-cut", 20.);
        const auto voices = std::clamp(static_cast<int>(std::lround(value("voices", 3))), 1, 8);
        const auto split = view.getX() + view.getWidth() * .52f;
        const auto left = juce::Rectangle<float>(view.getX(), view.getY(), split - view.getX() - 6, view.getHeight());
        const auto right = juce::Rectangle<float>(split + 6, view.getY(), view.getRight() - split - 6, view.getHeight());
        // Grid and titles.
        for (const auto& panel : {left, right}) {
            g.setColour(theme.colors.backdrop.withAlpha(.35f));
            g.fillRoundedRectangle(panel, 2.f);
            g.setColour(theme.colors.grid);
            for (int i = 1; i < 4; ++i) {
                g.drawVerticalLine(juce::roundToInt(panel.getX() + panel.getWidth() * i / 4.f), panel.getY() + 1, panel.getBottom() - 1);
                g.drawHorizontalLine(juce::roundToInt(panel.getY() + panel.getHeight() * i / 4.f), panel.getX() + 1, panel.getRight() - 1);
            }
        }
        // Left: two cycles of the left and right LFO.
        const auto centre = left.getCentreY();
        const auto lfo_y = [&](double value) { return centre - static_cast<float>(value) * (left.getHeight() / 2 - 8); };
        for (int channel = 0; channel < 2; ++channel) {
            juce::Path path;
            for (int x = 0; x <= static_cast<int>(left.getWidth()); ++x) {
                const auto cycles = 2. * x / std::max(1.f, left.getWidth());
                const auto v = wave(cycles + static_cast<double>(channel) * stereo / 360., shape);
                const auto at = left.getX() + static_cast<float>(x);
                if (x == 0) path.startNewSubPath(at, lfo_y(v));
                else path.lineTo(at, lfo_y(v));
            }
            g.setColour(channel ? theme.colors.focus : theme.colors.accent);
            g.strokePath(path, juce::PathStrokeType(channel ? 1.4f : 1.8f, juce::PathStrokeType::curved));
            const auto here = wave(phase_ + static_cast<double>(channel) * stereo / 360., shape);
            g.fillEllipse(left.getX() + left.getWidth() * static_cast<float>(phase_ - std::floor(phase_)) - 4.f, lfo_y(here) - 4.f, 8, 8);
        }
        ui::text(g, "LFO", {static_cast<int>(left.getX()) + 3, static_cast<int>(left.getY()) + 2, 34, 14}, theme.colors.muted, 9.5f);
        // Right: base delay and the moving tap positions (left above the line, right below it).
        const auto mid = right.getCentreY();
        const auto span = std::max(1., delay * 1.6 + std::max(1., depth));
        const auto x_of = [&](double ms) {
            return right.getX() + right.getWidth() * static_cast<float>(std::clamp((ms + std::max(1., depth)) / span, 0., 1.));
        };
        g.setColour(theme.colors.line);
        g.drawHorizontalLine(juce::roundToInt(mid), static_cast<int>(right.getX()) + 1, static_cast<int>(right.getRight()) - 1);
        g.setColour(theme.colors.muted.withAlpha(.65f));
        g.drawVerticalLine(juce::roundToInt(x_of(delay)), right.getY() + 2, right.getBottom() - 2);
        const auto base_x = x_of(delay);
        ui::text(g, juce::String(delay, delay < 10 ? 1 : 0) + " ms", {juce::roundToInt(base_x) + 3, static_cast<int>(right.getY()) + 2, 58, 13},
                 theme.colors.muted, 9.5f);
        const auto draw_tap = [&](double phase, double spread, bool left_side, float height) {
            const auto v = wave(phase, shape);
            const auto at = x_of(delay * spread + depth * v);
            const auto colour = left_side ? theme.colors.accent : theme.colors.focus;
            const auto y = left_side ? mid - height : mid;
            juce::Rectangle<float> bar(at - 2.f, y, 4.f, height);
            g.setColour(colour.withAlpha(.25f));
            g.fillRoundedRectangle(bar.expanded(2.f, 1.f), 2.f);
            g.setColour(colour.withAlpha(.95f));
            g.fillRoundedRectangle(bar, 1.5f);
        };
        const auto count = chorus ? voices : 1;
        for (int v = 0; v < count; ++v) {
            const auto spread = chorus && count > 1 ? .75 + .5 * static_cast<double>(v) / static_cast<double>(count - 1) : 1.;
            const auto voice_phase = chorus ? static_cast<double>(v) / static_cast<double>(count) : 0.;
            draw_tap(phase_ + voice_phase, spread, true, mid - right.getY() - 14);
            draw_tap(phase_ + voice_phase + stereo / 360., spread, false, right.getBottom() - mid - 14);
        }
        ui::text(g, chorus ? juce::String("CHORUS ") + juce::String(count) + (count == 1 ? " voice" : " voices")
                           : juce::String("FLANGER"),
                 {static_cast<int>(right.getX()) + 3, static_cast<int>(right.getY()) + 2, 110, 14}, theme.colors.ink, 9.5f, true);
        // Header and footer readouts.
        const auto note_name = [&](int choice) -> juce::String {
            static const std::array names{"Off", "1/32", "1/16 T", "1/16", "1/8 T", "1/16 D", "1/8", "1/4 T", "1/8 D",
                                          "1/4", "1/2 T", "1/4 D", "1/2"};
            return names[static_cast<std::size_t>(std::clamp(choice, 0, 12))];
        };
        const auto rate_text = sync > 0 ? note_name(sync) : juce::String(rate_hz, 2) + " Hz";
        ui::text(g, juce::String(chorus ? "CHORUS" : "FLANGER") + "  " + rate_text + "  Depth " + juce::String(depth, 1) +
                 " ms  " + juce::String(shape ? "Triangle" : "Sine"), header, theme.colors.ink, 10.5f, true);
        ui::text(g, juce::String("Base ") + juce::String(delay, 1) + " ms  Feedback " + juce::String(feedback, 0) + "%  Mix " +
                 juce::String(mix, 0) + "%" + (low_cut > 20. ? "  Low cut" : ""),
                 header, theme.colors.muted, 9.5f, false, juce::Justification::centredRight);
        g.setColour(theme.colors.accent);
        g.fillEllipse(static_cast<float>(footer.getX()), footer.getCentreY() - 3.f, 6, 6);
        ui::text(g, "Left", {footer.getX() + 9, footer.getY() + 1, 34, 14}, theme.colors.muted, 9.5f);
        g.setColour(theme.colors.focus);
        g.fillEllipse(static_cast<float>(footer.getX() + 44), footer.getCentreY() - 3.f, 6, 6);
        ui::text(g, "Right", {footer.getX() + 53, footer.getY() + 1, 38, 14}, theme.colors.muted, 9.5f);
        ui::text(g, juce::String("Stereo phase ") + juce::String(std::lround(stereo)) + " deg", footer, theme.colors.muted, 9.5f, false,
                 juce::Justification::centredRight);
        rim(g, theme, area);
    }

private:
    void timerCallback() override {
        const auto now = juce::Time::getMillisecondCounterHiRes();
        const auto elapsed = last_ ? (now - last_) / 1000. : 0.;
        last_ = now;
        const auto* sync_value = device_value(values_, "sync");
        const auto sync = sync_value ? static_cast<int>(std::lround(number(*sync_value))) : 0;
        const auto* rate_value = device_value(values_, "rate");
        auto rate = rate_value ? number(*rate_value) : .5;
        if (sync > 0) {
            static constexpr double ticks[]{0, 120, 160, 240, 320, 360, 480, 640, 720, 960, 1280, 1440, 1920};
            rate = 1000. / (ticks[static_cast<std::size_t>(std::clamp(sync, 0, 12))] * 500. / 960.);
        }
        phase_ += elapsed * std::max(0., rate);
        if (phase_ >= 1.) phase_ -= std::floor(phase_);
        repaint();
    }

    ui::Theme& theme;
    DeviceState values_;
    double phase_{};
    double last_{};
};

class ModulationPanel final : public ui::DevicePanel {
public:
    explicit ModulationPanel(ui::DevicePanelHost owner)
        : host(std::move(owner)), theme(host.theme), frames(theme), screen(theme) {
        setTitle("Modulation panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);
        frame(0, 0, width, second - gap, "Modulation");
        addAndMakeVisible(screen);
        screen.setBounds(8, 33, width - 16, 176);

        frame(0, second, 360, row, "Movement");
        knob("rate", "Rate", 8, second);
        menu("sync", "Sync", {108, second + 55, 112, 24});
        knob("depth", "Depth", 236, second);

        frame(368, second, width - 368, row, "Voice");
        menu("mode", "Mode", {392, second + 55, 112, 24});
        menu("lfo-shape", "LFO Shape", {520, second + 55, 112, 24});
        knob("voices", "Voices", 652, second);
        knob("stereo-phase", "Stereo Phase", 760, second);

        frame(0, third, 560, row, "Delay");
        knob("delay", "Base Delay", 64, third);
        knob("feedback", "Feedback", 232, third);
        knob("mix", "Mix", 400, third);

        frame(568, third, width - 568, row, "Tone");
        knob("low-cut", "Low Cut", 708, third);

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
    MovementScreen screen;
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

std::unique_ptr<ui::DevicePanel> make_modulation_panel(ui::DevicePanelHost host) {
    return std::make_unique<ModulationPanel>(std::move(host));
}

} // namespace kj::native
