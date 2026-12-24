#include "compressor_panel.hpp"

#include "components/LampButton.hpp"
#include "inspector/KeyPanel.hpp"
#include "panel/level_screens.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace kj::native {
namespace {
using ui::ControlLook;

// The order of the reading descriptors.
struct Measured { float input{-100}, key{-100}, left{}, right{}, output{-100}; };
Measured measured_from(const ReadingFeed::Values& values) { return {values[0], values[1], values[2], values[3], values[4]}; }

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }

constexpr LevelScale scale{0, -48, 12};

// Output level for each input level at rest, with the place of the sound on it.
class CurveScreen final : public juce::Component {
public:
    static constexpr float floor = -60;
    explicit CurveScreen(ui::Theme& appearance) : theme(appearance) { setInterceptsMouseClicks(false, false); }

    template <class Output> void show(Output output) {
        std::vector<float> next;
        for (int x = 0; x < getWidth(); ++x) next.push_back(output(floor - floor * static_cast<float>(x) / static_cast<float>(getWidth() - 1)));
        if (std::exchange(levels, next) != next) repaint();
    }
    void place(float level) {
        const auto x = juce::roundToInt(static_cast<float>(getWidth() - 1) * (1 - level / floor));
        if (std::exchange(at, x) != x) repaint();
    }
    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        const juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(getLocalBounds());
        well(g, theme, area);
        g.setColour(theme.colors.grid);
        for (int i = 1; i < 5; ++i) {
            g.drawVerticalLine(getWidth() * i / 5, 1, area.getBottom() - 1);
            g.drawHorizontalLine(getHeight() * i / 5, 1, area.getRight() - 1);
        }
        g.setColour(theme.colors.line);
        g.drawLine(1, area.getBottom() - 1, area.getRight() - 1, 1, 1);
        const auto y = [&](float level) { return area.getHeight() * level / floor; };
        juce::Path line;
        for (std::size_t x = 0; x < levels.size(); ++x)
            if (x) line.lineTo(static_cast<float>(x), y(levels[x])); else line.startNewSubPath(0, y(levels[x]));
        g.setColour(theme.colors.accent);
        g.strokePath(line, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved));
        if (at > 0 && !levels.empty()) {
            const auto x = std::min(static_cast<std::size_t>(at), levels.size() - 1);
            const auto dot = juce::Rectangle<float>(9, 9).withCentre({static_cast<float>(x), juce::jlimit(5.0f, area.getBottom() - 5, y(levels[x]))});
            g.setColour(theme.colors.focus);
            g.fillEllipse(dot);
        }
        rim(g, theme, area);
    }

private:
    ui::Theme& theme;
    std::vector<float> levels;
    int at{};
};

class CompressorPanel final : public ui::DevicePanel {
public:
    explicit CompressorPanel(ui::DevicePanelHost owner)
        : host(std::move(owner)), theme(host.theme), frames(theme), history(theme, scale), curve(theme), meters(theme, scale),
          curve_query(*std::ranges::find(host.provider.operations, "static-curve", &DeviceOperation::id)),
          equal(theme, "EQUAL LOUDNESS", "Plays the result as loud as the input, for a fair comparison") {
        setTitle("Compressor panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);
        frame(0, 0, width, second - gap, "Compressor");
        place("style", {136, 2, 130, 22});
        int x = width - 8;
        const auto heading = [&](ui::LampButton& button, int w) {
            x -= w;
            button.setBounds(x, 2, w, 22);
            x -= 4;
            addAndMakeVisible(button);
        };
        equal.onClick = [this] { listen("equal-loudness", !equal.getToggleState()); };
        heading(equal, 126);
        x -= 8;
        for (std::size_t i = listens.size(); i-- > 0;) {
            const auto& [name, value, w, help] = listens[i];
            auto& button = *(heard[i] = std::make_unique<ui::LampButton>(theme, name, help));
            button.setTitle("Listen to " + juce::String(name).toLowerCase());
            button.onClick = [this, value, &button] { listen("listen", button.getToggleState() ? std::int32_t{0} : value); };
            heading(button, w);
        }
        captions.push_back({nullptr, "Listen to", {x - 60, 2, 58, 22}});
        for (auto* child : std::initializer_list<juce::Component*>{&history, &curve, &meters}) addAndMakeVisible(child);
        history.setBounds(8, 33, 560, 176);
        curve.setBounds(576, 33, 176, 176);
        meters.setBounds(760, 33, 132, 176);

        frame(0, second, 380, row, "Level");
        x = 8;
        for (const auto& [id, name] : {std::pair{"threshold", "Threshold"}, {"ratio", "Ratio"}, {"knee", "Knee"}, {"range", "Range"}})
            knob(id, name, std::exchange(x, x + 91), second);
        frame(388, second, width - 388, row, "Time");
        x = 400;
        knob("attack", "Attack", std::exchange(x, x + cell), second);
        knob("release", "Release", std::exchange(x, x + cell), second);
        lamp("auto-release", "Auto", std::exchange(x, x + 56), second);
        knob("hold", "Hold", std::exchange(x, x + cell), second);
        menu("lookahead", "Look-ahead", {x + 14, second + 44, 140, 24});

        frame(0, third, 430, row, "Key");
        if (host.key) {
            addAndMakeVisible(*host.key);
            host.key->setBounds(0, third + 14, 244, ui::KeyPanel::height);
        }
        knob("key-low-cut", "Low cut", 244, third);
        knob("key-high-cut", "High cut", 244 + cell, third);
        frame(438, third, width - 438, row, "Output");
        x = 446;
        knob("makeup", "Makeup", std::exchange(x, x + cell), third);
        lamp("auto-makeup", "Auto", std::exchange(x, x + 56), third);
        knob("mix", "Mix", std::exchange(x, x + cell), third);
        knob("link", "Link", std::exchange(x, x + cell), third);
        menu("target", "Target", {x + 6, third + 45, 104, 22});
        menu("oversampling", "Oversampling", {x + 6, third + 86, 104, 22});
        setSize(width, third + row);
        frames.setBounds(getLocalBounds());
        show_listening();
    }

    void show(const DeviceState& next) override {
        state = next;
        update();
        show_listening();
    }
    void hear(std::string_view parameter, const ParameterValue& value) override {
        for (auto& item : state.parameters)
            if (item.id == parameter) item.value = value;
        update();
    }
    void measured(std::span<const ReadingFeed::Values> entries) override {
        std::vector<LevelEntry> levels;
        for (const auto& values : entries) {
            const auto now = measured_from(values);
            levels.push_back({now.input, now.left, now.right, now.output});
        }
        history.add(levels);
        meters.add(levels);
        float key = -100;
        for (const auto& values : entries) key = std::max(key, measured_from(values).key);
        key_level = std::max(key, key_level - 0.4f * static_cast<float>(entries.size()));
        curve.place(key_level);
        // The outer ring of the threshold follows the level that it is compared with.
        auto& ring = threshold->getProperties();
        const auto position = threshold->valueToProportionOfLength(juce::jlimit(threshold->getMinimum(), threshold->getMaximum(), double(key_level)));
        ring.set(ui::Theme::modulation_low, 0.0);
        ring.set(ui::Theme::modulation_high, position);
        threshold->repaint();
    }
    void paintOverChildren(juce::Graphics& g) override {
        for (const auto& caption : captions)
            ui::text(g, caption.name, caption.area, theme.colors.muted.withMultipliedAlpha(caption.control ? caption.control->getAlpha() : 1.0f), 10.5f,
                     false, juce::Justification::centred);
    }

private:
    static constexpr int width = 900, gap = 8, row = 122, second = 224, third = second + row + gap, cell = 90;
    struct Listen { const char* name; std::int32_t value; int width; const char* help; };
    static constexpr std::array<Listen, 3> listens{{{"KEY", 2, 54, "Hear what the detector hears, after the key filters"},
                                                    {"DIFFERENCE", 1, 98, "Hear only what the compressor changes"},
                                                    {"INPUT", 3, 64, "Hear the sound before the compressor, at the same time"}}};
    struct Caption { juce::Component* control; juce::String name; juce::Rectangle<int> area; };
    struct Placed { const ParameterDescriptor* descriptor; juce::Component* control; };

    ui::DevicePanelHost host;
    ui::Theme& theme;
    ui::ControlPanels frames;
    LevelHistory history;
    CurveScreen curve;
    LevelMeters meters;
    const DeviceOperation& curve_query;
    ui::LampButton equal;
    std::array<std::unique_ptr<ui::LampButton>, listens.size()> heard;
    juce::Slider* threshold{};
    std::vector<Placed> placed;
    std::vector<Caption> captions;
    DeviceState state;
    float key_level{-100};

    void frame(int x, int y, int w, int h, const juce::String& name) { frames.panels.push_back({{x, y, w, h}, name}); }
    juce::Component& place(std::string_view id, juce::Rectangle<int> area) {
        auto& made = host.control(id, ControlLook::standard);
        addAndMakeVisible(made);
        made.setBounds(area);
        placed.push_back({&*std::ranges::find(host.provider.parameters, id, &ParameterDescriptor::id), &made});
        return made;
    }
    void knob(std::string_view id, const juce::String& name, int x, int y) {
        auto& made = place(id, {x + 3, y + 31, cell - 6, 70});
        captions.push_back({&made, name, {x, y + 103, cell, 14}});
        if (id == "threshold") threshold = dynamic_cast<juce::Slider*>(&made);
    }
    void lamp(std::string_view id, const juce::String& name, int x, int y) {
        captions.push_back({&place(id, {x + 12, y + 46, 32, 28}), name, {x, y + 103, 56, 14}});
    }
    void menu(std::string_view id, const juce::String& name, juce::Rectangle<int> area) {
        captions.push_back({&place(id, area), name, area.translated(0, -15).withHeight(14)});
    }

    void listen(std::string_view id, const ParameterValue& value) {
        if (host.listen) host.listen(id, value);
        show_listening();
    }
    void show_listening() {
        const auto active = host.listening ? host.listening() : std::vector<DeviceParameter>{};
        const auto value = [&](std::string_view id) {
            const auto found = std::ranges::find(active, id, &DeviceParameter::id);
            return found == active.end() ? 0.0 : number(found->value);
        };
        for (std::size_t i = 0; i < heard.size(); ++i)
            heard[i]->setToggleState(value("listen") == listens[i].value, juce::dontSendNotification);
        equal.setToggleState(value("equal-loudness") != 0, juce::dontSendNotification);
    }
    bool acts(const ParameterDescriptor& descriptor) const {
        return std::ranges::all_of(descriptor.active_when, [&](const ParameterCondition& condition) {
            const auto* value = device_value(state, condition.parameter);
            return value && std::ranges::any_of(condition.values, [&](std::int32_t allowed) { return number(*value) == allowed; });
        });
    }
    void update() {
        if (const auto* level = device_value(state, "threshold")) history.show_line(static_cast<float>(number(*level)));
        curve.show([&](float level) {
            const std::array arguments{DeviceParameter{"level", static_cast<double>(level)}};
            return static_cast<float>(number(curve_query.query({state, {}, arguments}).front().value));
        });
        for (const auto& item : placed) item.control->setAlpha(acts(*item.descriptor) ? 1.0f : 0.4f);
        repaint();
    }
};
} // namespace

std::unique_ptr<ui::DevicePanel> make_compressor_panel(ui::DevicePanelHost host) { return std::make_unique<CompressorPanel>(std::move(host)); }

} // namespace kj::native
