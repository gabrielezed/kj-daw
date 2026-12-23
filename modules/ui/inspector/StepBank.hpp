#pragma once

#include "DeviceControl.hpp"

namespace kj::ui {

// One row of faders for the steps of a pattern, built from parameters that share a descriptor bank. A drag
// draws across several steps and writes them together when it ends. Left and Right choose a step, Up and Down
// move it by 5 and Shift+Up and Shift+Down by 1, double-click restores its default.
class StepBank final : public juce::Component, public juce::SettableTooltipClient {
public:
    using Changes = std::vector<std::pair<std::string, ParameterValue>>;
    static constexpr int step_width = 26, name_height = 16, label_height = 15;

    StepBank(Theme& appearance, juce::String title, std::function<void(Changes)> commit)
        : theme(appearance), name(std::move(title)), write(std::move(commit)) {
        setTitle(name + " steps");
        setWantsKeyboardFocus(true);
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    void add(const ParameterDescriptor& descriptor) { steps.push_back({&descriptor, 0, 0, true}); }
    int capacity() const { return static_cast<int>(steps.size()); }
    int shown() const { return static_cast<int>(std::ranges::count(steps, true, &Step::active)); }

    void show(const DeviceState& state) {
        for (auto& step : steps) {
            if (const auto* value = device_value(state, step.descriptor->id))
                step.stored = std::visit([](auto item) { return static_cast<double>(item); }, *value);
            step.active = std::ranges::all_of(step.descriptor->active_when, [&](const ParameterCondition& condition) {
                const auto* value = device_value(state, condition.parameter);
                return value && std::ranges::any_of(condition.values, [&](std::int32_t allowed) {
                    return std::visit([&](auto item) { return static_cast<double>(item) == allowed; }, *value);
                });
            });
            if (!drawing) step.value = step.stored;
        }
        selected = juce::jlimit(0, std::max(0, shown() - 1), selected);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        text(g, name, {0, 0, getWidth(), name_height}, theme.colors.muted, 11.5f, true);
        if (drawing || hasKeyboardFocus(false)) {
            const auto& step = steps[static_cast<std::size_t>(selected)];
            text(g, juce::String(std::string(step.descriptor->label)) + ": " + quantity_text(*step.descriptor, step.value),
                 {getWidth() - 140, 0, 140, name_height}, theme.colors.ink, 11.5f, false, juce::Justification::centredRight);
        }
        const auto track = slot_area();
        for (int i = 0; i < shown(); ++i) {
            const auto& step = steps[static_cast<std::size_t>(i)];
            const juce::Rectangle<int> cell(i * step_width, track.getY(), step_width, track.getHeight());
            const auto well = cell.reduced(4, 0).toFloat();
            g.setColour(theme.colors.backdrop);
            g.fillRoundedRectangle(well, 2.0f);
            const auto position = position_of(step);
            const auto lit = well.withTop(well.getBottom() - static_cast<float>(position) * well.getHeight());
            // Every fourth step is brighter, so the beat reads at a glance.
            const auto colour = i % 4 == 0 ? theme.colors.accent : theme.colors.accent.interpolatedWith(theme.colors.panel, 0.35f);
            g.setColour(colour.withAlpha(0.45f));
            g.fillRoundedRectangle(lit, 2.0f);
            // The cap lights like the panel LEDs.
            g.setColour(position > 0 ? colour : theme.colors.line);
            g.fillRoundedRectangle(well.withTop(std::min(lit.getY(), well.getBottom() - 4.0f)).withHeight(4.0f), 1.5f);
            if (i == selected && hasKeyboardFocus(false)) {
                g.setColour(theme.colors.focus);
                g.drawRoundedRectangle(well.expanded(1.5f), 3.0f, 1.0f);
            }
            text(g, juce::String(std::string(step.descriptor->label)), {cell.getX(), track.getBottom(), step_width, label_height},
                 i % 4 == 0 ? theme.colors.ink : theme.colors.muted, 10, false, juce::Justification::centred);
        }
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() || !shown()) return;
        drawing = true;
        last = e.getPosition();
        draw(e.getPosition());
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (!drawing) return;
        // Fills the steps a fast mouse jumps over.
        const auto from = step_at(last.x), to = step_at(e.x);
        for (int i = from; i != to; i += to > from ? 1 : -1) {
            const auto x = i * step_width + step_width / 2;
            const auto share = e.x == last.x ? 1.0 : juce::jlimit(0.0, 1.0, double(x - last.x) / (e.x - last.x));
            draw({x, last.y + juce::roundToInt(share * (e.y - last.y))});
        }
        draw(e.getPosition());
        last = e.getPosition();
    }
    void mouseUp(const juce::MouseEvent&) override { finish(); }
    void mouseDoubleClick(const juce::MouseEvent& e) override {
        if (!shown()) return;
        selected = step_at(e.x);
        auto& step = steps[static_cast<std::size_t>(selected)];
        step.value = std::visit([](auto item) { return static_cast<double>(item); }, step.descriptor->initial);
        finish();
    }
    bool keyPressed(const juce::KeyPress& key) override {
        if (!shown()) return false;
        const auto code = key.getKeyCode();
        if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) {
            selected = juce::jlimit(0, shown() - 1, selected + (code == juce::KeyPress::rightKey ? 1 : -1));
            repaint();
            return true;
        }
        if (code != juce::KeyPress::upKey && code != juce::KeyPress::downKey) return false;
        auto& step = steps[static_cast<std::size_t>(selected)];
        const auto amount = key.getModifiers().isShiftDown() ? 0.01 : 0.05;
        set(step, position_of(step) + (code == juce::KeyPress::upKey ? amount : -amount));
        finish();
        return true;
    }
    void focusGained(FocusChangeType) override { repaint(); }
    void focusLost(FocusChangeType) override { repaint(); }

private:
    struct Step { const ParameterDescriptor* descriptor; double value, stored; bool active; };

    juce::Rectangle<int> slot_area() const {
        return getLocalBounds().withTrimmedTop(name_height + 2).withTrimmedBottom(label_height);
    }
    int step_at(int x) const { return juce::jlimit(0, std::max(0, shown() - 1), x / step_width); }
    static double position_of(const Step& step) {
        return scale_position(step.descriptor->scale, step.descriptor->minimum, step.descriptor->maximum, step.value);
    }
    static void set(Step& step, double position) {
        const auto& d = *step.descriptor;
        const auto value = scale_value(d.scale, d.minimum, d.maximum, juce::jlimit(0.0, 1.0, position));
        step.value = juce::jlimit(d.minimum, d.maximum, d.step > 0 ? std::round(value / d.step) * d.step : value);
    }
    void draw(juce::Point<int> at) {
        const auto track = slot_area();
        selected = step_at(at.x);
        set(steps[static_cast<std::size_t>(selected)], 1.0 - double(at.y - track.getY()) / std::max(1, track.getHeight()));
        repaint();
    }
    void finish() {
        drawing = false;
        Changes changes;
        for (const auto& step : steps) {
            if (step.value == step.stored) continue;
            changes.emplace_back(std::string(step.descriptor->id), step.descriptor->kind == ParameterKind::integer
                ? ParameterValue(static_cast<std::int32_t>(step.value)) : ParameterValue(step.value));
        }
        repaint();
        if (!changes.empty()) write(std::move(changes));
    }

    Theme& theme;
    juce::String name;
    std::function<void(Changes)> write;
    std::vector<Step> steps;
    juce::Point<int> last;
    int selected{};
    bool drawing{};
};

} // namespace kj::ui
