#include "limiter_panel.hpp"

#include "components/LampButton.hpp"
#include "panel/level_screens.hpp"

#include <vector>

namespace kj::native {
namespace {
using ui::ControlLook;

// The input is measured after Gain, so it often stands above the ceiling. That is the part the limiter removes.
constexpr LevelScale scale{12, -30, 6, 1'000};

class LimiterPanel final : public ui::DevicePanel {
public:
    explicit LimiterPanel(ui::DevicePanelHost owner)
        : host(std::move(owner)), theme(host.theme), frames(theme), history(theme, scale), meters(theme, scale),
          difference(theme, "DIFFERENCE", "Hear only what the limiter takes away"),
          equal(theme, "EQUAL LOUDNESS", "Plays the result as loud as the input, for a fair comparison") {
        setTitle("Limiter panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);
        frame(0, 0, width, second - gap, "Limiter");
        place("style", {106, 2, 130, 22});
        difference.setTitle("Listen to difference");
        difference.onClick = [this] { listen("listen", difference.getToggleState() ? std::int32_t{0} : std::int32_t{1}); };
        equal.onClick = [this] { listen("equal-loudness", !equal.getToggleState()); };
        addAndMakeVisible(difference);
        addAndMakeVisible(equal);
        equal.setBounds(width - 134, 2, 126, 22);
        difference.setBounds(width - 244, 2, 98, 22);
        captions.push_back({"Listen to", {width - 306, 2, 58, 22}});

        place("gain", {8, 32, 76, 162}, ControlLook::fader);
        captions.push_back({"Gain", {8, 195, 76, 14}});
        addAndMakeVisible(history);
        addAndMakeVisible(meters);
        history.setBounds(92, 33, width - 92 - 156, 176);
        meters.setBounds(width - 148, 33, 140, 176);

        frame(0, second, 300, row, "Time");
        knob("lookahead", "Look-ahead", 12);
        knob("release", "Release", 12 + cell);
        place("auto-release", {12 + 2 * cell + 24, second + 46, 32, 28});
        captions.push_back({"Auto", {12 + 2 * cell, second + 103, 80, 14}});
        frame(308, second, width - 308, row, "Output");
        knob("ceiling", "Ceiling", 330);
        knob("link", "Link", 330 + cell + 24);
        place("oversampling", {width - 136, second + 55, 112, 22});
        captions.push_back({"Oversampling", {width - 136, second + 103, 112, 14}});
        setSize(width, second + row);
        frames.setBounds(getLocalBounds());
        show_listening();
    }

    void show(const DeviceState& state) override {
        if (const auto* level = device_value(state, "ceiling")) hear("ceiling", *level);
        show_listening();
    }
    void hear(std::string_view parameter, const ParameterValue& value) override {
        if (parameter == "ceiling") history.show_line(static_cast<float>(std::get<double>(value)));
    }
    void measured(std::span<const ReadingFeed::Values> entries) override {
        std::vector<LevelEntry> levels;
        for (const auto& values : entries) levels.push_back({values[0], values[1], values[2], values[3]}); // The order of the readings.
        history.add(levels);
        meters.add(levels);
    }
    void paintOverChildren(juce::Graphics& g) override {
        for (const auto& caption : captions) ui::text(g, caption.name, caption.area, theme.colors.muted, 10.5f, false, juce::Justification::centred);
    }

private:
    static constexpr int width = 720, gap = 8, row = 122, second = 224, cell = 90;
    struct Caption { juce::String name; juce::Rectangle<int> area; };

    ui::DevicePanelHost host;
    ui::Theme& theme;
    ui::ControlPanels frames;
    LevelHistory history;
    LevelMeters meters;
    ui::LampButton difference, equal;
    std::vector<Caption> captions;

    void frame(int x, int y, int w, int h, const juce::String& name) { frames.panels.push_back({{x, y, w, h}, name}); }
    void place(std::string_view id, juce::Rectangle<int> area, ControlLook look = ControlLook::standard) {
        auto& made = host.control(id, look);
        addAndMakeVisible(made);
        made.setBounds(area);
    }
    void knob(std::string_view id, const juce::String& name, int x) {
        place(id, {x + 3, second + 31, cell - 6, 70});
        captions.push_back({name, {x, second + 103, cell, 14}});
    }

    void listen(std::string_view id, const ParameterValue& value) {
        if (host.listen) host.listen(id, value);
        show_listening();
    }
    void show_listening() {
        const auto active = host.listening ? host.listening() : std::vector<DeviceParameter>{};
        const auto lit = [&](std::string_view id) { return std::ranges::find(active, id, &DeviceParameter::id) != active.end(); };
        difference.setToggleState(lit("listen"), juce::dontSendNotification);
        equal.setToggleState(lit("equal-loudness"), juce::dontSendNotification);
    }
};
} // namespace

std::unique_ptr<ui::DevicePanel> make_limiter_panel(ui::DevicePanelHost host) { return std::make_unique<LimiterPanel>(std::move(host)); }

} // namespace kj::native
