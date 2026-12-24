#include "distortion_panel.hpp"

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
struct Measured { float input{-100}, key{-100}, drive{}, output{-100}; };
Measured measured_from(const ReadingFeed::Values& values) { return {values[0], values[1], values[2], values[3]}; }

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }

// The output for every input from -1 to 1, and beside it one cycle of a sine at the level of the sound, before and after.
// The height follows the largest output, because the automatic level makes a driven curve small.
class ShapeScreen final : public juce::Component {
public:
    // Closer together around zero, where a driven curve is steep.
    static constexpr int points = 161, middle = points / 2;
    static float input(int point) {
        const auto part = static_cast<float>(point - middle) / middle;
        return part * std::abs(part);
    }
    using Curve = std::array<float, points>;
    explicit ShapeScreen(ui::Theme& appearance) : theme(appearance) { setInterceptsMouseClicks(false, false); }

    void show(const Curve& next) {
        if (std::exchange(curve, next) != next) repaint();
    }
    // The peak of the sound, where 1 is full scale.
    void place(float next) {
        next = std::min(next, 1.0f);
        if (std::abs(size - next) > 0.004f) { size = next; repaint(); }
    }
    void paint(juce::Graphics& g) override {
        auto area = getLocalBounds();
        const auto shape = area.removeFromLeft((area.getWidth() - 8) / 2);
        area.removeFromLeft(8);
        const auto largest = std::max(1e-6f, std::abs(*std::ranges::max_element(curve, {}, [](float y) { return std::abs(y); })));

        const auto left = shape.toFloat();
        frame(g, left);
        const auto x = [&](float in) { return left.getX() + 1 + (left.getWidth() - 2) * (in + 1) / 2; };
        const auto y = [&](float value) { return left.getCentreY() - value / largest * (left.getHeight() / 2 - 12); };
        juce::Path line, live;
        for (int i = 0; i < points; ++i) {
            const auto value = y(curve[static_cast<std::size_t>(i)]);
            if (i) line.lineTo(x(input(i)), value); else line.startNewSubPath(x(input(i)), value);
        }
        for (int i = 0; size > 0.001f && i <= 80; ++i) {
            const auto part = static_cast<float>(i - 40) / 40, in = size * part * std::abs(part);
            if (i) live.lineTo(x(in), y(output(in))); else live.startNewSubPath(x(in), y(output(in)));
        }
        g.setColour(theme.colors.accent);
        g.strokePath(line, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved));
        g.setColour(theme.colors.focus);
        g.strokePath(live, juce::PathStrokeType(3.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        ui::text(g, "Curve", shape.reduced(6, 3).removeFromTop(14), theme.colors.muted, 10);

        const auto right = area.toFloat();
        frame(g, right);
        const auto level = size > 0.001f ? size : 0.25f; // In silence, a sine at -12 dBFS.
        juce::Path before, after;
        float top = level;
        for (int i = 0; i < points; ++i) top = std::max(top, std::abs(output(level * input(i))));
        for (int i = 0; i < 2 * points; ++i) {
            const auto part = static_cast<float>(i) / (2 * points - 1);
            const auto in = level * std::sin(juce::MathConstants<float>::twoPi * part), out = output(in);
            const auto at = right.getX() + 1 + (right.getWidth() - 2) * part;
            const auto height = [&](float value) { return right.getCentreY() - value / top * (right.getHeight() / 2 - 12); };
            if (i) { before.lineTo(at, height(in)); after.lineTo(at, height(out)); }
            else { before.startNewSubPath(at, height(in)); after.startNewSubPath(at, height(out)); }
        }
        g.setColour(theme.colors.muted.withAlpha(0.7f));
        g.strokePath(before, juce::PathStrokeType(1.2f));
        g.setColour(theme.colors.accent);
        g.strokePath(after, juce::PathStrokeType(1.8f));
        ui::text(g, "Sine", area.reduced(6, 3).removeFromTop(14), theme.colors.muted, 10);
        rim(g, theme, left);
        rim(g, theme, right);
    }

private:
    ui::Theme& theme;
    Curve curve{};
    float size{};

    float output(float x) const {
        const auto part = std::copysign(std::sqrt(std::abs(x)), x);
        const auto place = juce::jlimit(0.0f, points - 1.001f, (part + 1) * middle);
        const auto i = static_cast<std::size_t>(place);
        return curve[i] + (curve[i + 1] - curve[i]) * (place - static_cast<float>(i));
    }
    void frame(juce::Graphics& g, juce::Rectangle<float> area) const {
        well(g, theme, area);
        g.setColour(theme.colors.grid);
        for (int i = 1; i < 4; ++i) {
            g.drawVerticalLine(juce::roundToInt(area.getX() + area.getWidth() * static_cast<float>(i) / 4), area.getY() + 1, area.getBottom() - 1);
            g.drawHorizontalLine(juce::roundToInt(area.getY() + area.getHeight() * static_cast<float>(i) / 4), area.getX() + 1, area.getRight() - 1);
        }
    }
};

// Input and output. The number is the peak of the last second.
class InOutMeters final : public juce::Component {
public:
    explicit InOutMeters(ui::Theme& appearance) : theme(appearance) { setInterceptsMouseClicks(false, false); }

    void add(std::span<const ReadingFeed::Values> next) {
        for (const auto& values : next) {
            const auto now = measured_from(values);
            levels[0].add(now.input);
            levels[1].add(now.output);
        }
        repaint();
    }
    void paint(juce::Graphics& g) override {
        constexpr int top = 16, foot = 18;
        const auto column = getWidth() / 2;
        for (int i = 0; i < 2; ++i) {
            const auto& level = levels[static_cast<std::size_t>(i)];
            const auto held = *std::ranges::max_element(level.recent);
            const juce::Rectangle<float> area(static_cast<float>(i * column + column / 2 - 8), top, 16, static_cast<float>(getHeight() - top - foot));
            ui::text(g, i ? "OUT" : "IN", {i * column, 0, column, 14}, theme.colors.muted, 10.5f, true, juce::Justification::centred);
            well(g, theme, area);
            g.setColour(level.shown > -0.05f ? theme.colors.danger : theme.colors.meter);
            g.fillRect(area.withTop(area.getBottom() - juce::jlimit(0.0f, 1.0f, (level.shown + 48) / 48) * area.getHeight()));
            rim(g, theme, area);
            ui::text(g, held <= -99 ? "-inf" : juce::String(held, 1), {i * column, getHeight() - 15, column, 14},
                     held > 0 ? theme.colors.danger : theme.colors.ink, 10.5f, false, juce::Justification::centred);
        }
    }

private:
    struct Level {
        float shown{-100};
        std::array<float, 100> recent = [] { std::array<float, 100> list; list.fill(-100); return list; }();
        std::size_t end{};
        void add(float now) {
            shown = std::max(now, shown - 0.4f); // 40 dB per second
            recent[end] = now;
            end = (end + 1) % recent.size();
        }
    };
    ui::Theme& theme;
    std::array<Level, 2> levels;
};

class DistortionPanel final : public ui::DevicePanel {
public:
    explicit DistortionPanel(ui::DevicePanelHost owner)
        : host(std::move(owner)), theme(host.theme), frames(theme), shape(theme), meters(theme),
          curve_query(*std::ranges::find(host.provider.operations, "static-curve", &DeviceOperation::id)),
          key(theme, "KEY", "Hear the key that React listens to"),
          difference(theme, "DIFFERENCE", "Hear only what the distortion changes"),
          equal(theme, "EQUAL LOUDNESS", "Plays the result as loud as the input, for a fair comparison") {
        setTitle("Distortion panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);
        frame(0, 0, width, second - gap, "Distortion");
        place("style", {116, 2, 130, 22});
        key.setTitle("Listen to key");
        difference.setTitle("Listen to difference");
        key.onClick = [this] { listen("listen", std::int32_t{key.getToggleState() ? 0 : 2}); };
        difference.onClick = [this] { listen("listen", std::int32_t{difference.getToggleState() ? 0 : 1}); };
        equal.onClick = [this] { listen("equal-loudness", !equal.getToggleState()); };
        for (auto* child : std::initializer_list<juce::Component*>{&shape, &meters, &key, &difference, &equal}) addAndMakeVisible(child);
        equal.setBounds(width - 134, 2, 126, 22);
        difference.setBounds(width - 244, 2, 98, 22);
        key.setBounds(width - 302, 2, 54, 22);
        captions.push_back({nullptr, "Listen to", {width - 364, 2, 58, 22}});

        drive = dynamic_cast<juce::Slider*>(&place("drive", {8, 32, 76, 162}, ControlLook::fader));
        captions.push_back({nullptr, "Drive", {8, 195, 76, 14}});
        shape.setBounds(100, 33, width - 100 - 108, 176);
        meters.setBounds(width - 100, 33, 92, 176);

        frame(0, second, 200, row, "Curve");
        knob("hardness", "Hardness", 8, second);
        knob("bias", "Bias", 8 + cell, second);
        frame(208, second, 392, row, "Tone");
        int x = 224;
        for (const auto& [id, name] : {std::pair{"low-split", "Low split"}, {"clean-lows", "Clean lows"}, {"focus", "Focus"}, {"tone", "Tone"}})
            knob(id, name, std::exchange(x, x + cell), second);
        frame(608, second, width - 608, row, "Output");
        knob("output", "Level", 616, second);
        lamp("auto-level", "Auto", 616 + cell, second);
        knob("mix", "Mix", 616 + cell + 56, second);

        frame(0, third, 600, row, "React");
        if (host.key) {
            addAndMakeVisible(*host.key);
            host.key->setBounds(0, third + 14, 230, ui::KeyPanel::height);
        }
        x = 232;
        for (const auto& [id, name] : {std::pair{"react", "Amount"}, {"react-threshold", "Threshold"}, {"react-attack", "Attack"}, {"react-release", "Release"}})
            knob(id, name, std::exchange(x, x + cell), third);
        frame(608, third, width - 608, row, "Setup");
        menu("target", "Target", {624, third + 56, 120, 22});
        menu("oversampling", "Oversampling", {760, third + 56, 120, 22});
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
        if (entries.empty()) return;
        meters.add(entries);
        const auto fall = 0.4f * static_cast<float>(entries.size());
        input_level -= fall;
        key_level -= fall;
        for (const auto& values : entries) {
            input_level = std::max(input_level, measured_from(values).input);
            key_level = std::max(key_level, measured_from(values).key);
        }
        shape.place(std::pow(10.0f, input_level / 20));
        if (const auto used = measured_from(entries.back()).drive; std::abs(used - used_drive) > 0.05f || !running) {
            used_drive = used;
            running = true;
            show_curve();
            repaint(drive_mark());
        }
        // The outer ring of the threshold follows the level that it is compared with.
        auto& ring = threshold->getProperties();
        ring.set(ui::Theme::modulation_low, 0.0);
        ring.set(ui::Theme::modulation_high, threshold->valueToProportionOfLength(juce::jlimit(threshold->getMinimum(), threshold->getMaximum(), double(key_level))));
        threshold->repaint();
    }
    void paintOverChildren(juce::Graphics& g) override {
        for (const auto& caption : captions)
            ui::text(g, caption.name, caption.area, theme.colors.muted.withMultipliedAlpha(caption.control ? caption.control->getAlpha() : 1.0f), 10.5f,
                     false, juce::Justification::centred);
        // The drive in use, beside the fader: a bar from the set value to where the key moved it.
        if (!running || value_of("react") == 0) return;
        const auto y = [&](double value) { return static_cast<float>(drive->getY() + drive->getPositionOfValue(value)); };
        const auto area = drive_mark().toFloat();
        const auto from = y(value_of("drive")), to = y(used_drive);
        g.setColour(theme.colors.focus.withAlpha(0.6f));
        g.fillRect(juce::Rectangle<float>(area.getX() + 3, std::min(from, to), 4, std::abs(to - from)));
        g.setColour(theme.colors.focus);
        g.fillRect(area.getX(), to - 1, 10.0f, 2.0f);
    }

private:
    static constexpr int width = 900, gap = 8, row = 122, second = 224, third = second + row + gap, cell = 92;
    struct Caption { juce::Component* control; juce::String name; juce::Rectangle<int> area; };
    struct Placed { const ParameterDescriptor* descriptor; juce::Component* control; };

    ui::DevicePanelHost host;
    ui::Theme& theme;
    ui::ControlPanels frames;
    ShapeScreen shape;
    InOutMeters meters;
    const DeviceOperation& curve_query;
    ui::LampButton key, difference, equal;
    juce::Slider* drive{};
    juce::Slider* threshold{};
    std::vector<Placed> placed;
    std::vector<Caption> captions;
    DeviceState state;
    float input_level{-100}, key_level{-100}, used_drive{};
    bool running{};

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
        if (id == "react-threshold") threshold = dynamic_cast<juce::Slider*>(&made);
    }
    void lamp(std::string_view id, const juce::String& name, int x, int y) {
        captions.push_back({&place(id, {x + 12, y + 46, 32, 28}), name, {x, y + 103, 56, 14}});
    }
    void menu(std::string_view id, const juce::String& name, juce::Rectangle<int> area) {
        captions.push_back({&place(id, area), name, area.translated(0, -17).withHeight(14)});
    }
    juce::Rectangle<int> drive_mark() const { return {drive->getBounds().getCentreX() + 16, drive->getY(), 10, drive->getHeight()}; }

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
        difference.setToggleState(value("listen") == 1, juce::dontSendNotification);
        key.setToggleState(value("listen") == 2, juce::dontSendNotification);
        equal.setToggleState(value("equal-loudness") != 0, juce::dontSendNotification);
    }
    double value_of(std::string_view id) const {
        const auto* value = device_value(state, id);
        return value ? number(*value) : 0;
    }
    bool acts(const ParameterDescriptor& descriptor) const {
        if (descriptor.id == "clean-lows") return value_of("low-split") > 20;
        if (descriptor.id.starts_with("react-")) return value_of("react") != 0;
        return std::ranges::all_of(descriptor.active_when, [&](const ParameterCondition& condition) {
            const auto value = value_of(condition.parameter);
            return std::ranges::any_of(condition.values, [&](std::int32_t allowed) { return value == allowed; });
        });
    }
    void show_curve() {
        if (state.parameters.empty()) return;
        auto shown = state;
        if (running && value_of("react") != 0)
            for (auto& item : shown.parameters) if (item.id == "drive") item.value = static_cast<double>(used_drive);
        ShapeScreen::Curve curve{};
        constexpr int middle = ShapeScreen::middle;
        for (int i = 1; i <= middle; ++i) {
            const std::array arguments{DeviceParameter{"level", 40 * std::log10(static_cast<double>(i) / middle)}};
            const auto out = curve_query.query({shown, {}, arguments});
            curve[static_cast<std::size_t>(middle + i)] = static_cast<float>(number(out[0].value));
            curve[static_cast<std::size_t>(middle - i)] = static_cast<float>(number(out[1].value));
        }
        shape.show(curve);
    }
    void update() {
        show_curve();
        for (const auto& item : placed) item.control->setAlpha(acts(*item.descriptor) ? 1.0f : 0.4f);
        repaint();
    }
};
} // namespace

std::unique_ptr<ui::DevicePanel> make_distortion_panel(ui::DevicePanelHost host) { return std::make_unique<DistortionPanel>(std::move(host)); }

} // namespace kj::native
