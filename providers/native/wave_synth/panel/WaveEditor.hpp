#pragma once

#include "components/LampButton.hpp"
#include "inspector/DevicePanel.hpp"
#include "wave_synth/user_waves.hpp"

#include <algorithm>
#include <cmath>
#include <set>

namespace kj::native::wave_synth_detail {

// Draws one user wave as 256 points or as the levels of its 128 harmonics. One stroke is one change. The arrow keys
// choose a place and move it, with Shift in small steps.
class WaveCanvas final : public juce::Component {
public:
    explicit WaveCanvas(ui::Theme& appearance) : theme(appearance) {
        setTitle("Wave drawing");
        setWantsKeyboardFocus(true);
        setMouseCursor(juce::MouseCursor::CrosshairCursor);
    }

    void show(const UserWave& wave, bool as_harmonics) {
        harmonic = as_harmonics;
        values.clear();
        if (harmonic) for (const auto& item : user_wave_as_harmonics(wave)) values.push_back(std::sqrt(item.amplitude));
        else for (const auto point : user_wave_as_points(wave)) values.push_back(point / static_cast<double>(user_wave_point_limit));
        changed.clear();
        drawing = false;
        selected = std::min(selected, static_cast<int>(values.size()) - 1);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        g.setColour(theme.colors.well);
        g.fillRoundedRectangle(area, 3.0f);
        g.setColour(theme.colors.grid);
        for (int i = 1; i < 8; ++i) g.drawVerticalLine(getWidth() * i / 8, 1, area.getBottom() - 1);
        for (int i = 1; i < 4; ++i) g.drawHorizontalLine(getHeight() * i / 4, 1, area.getRight() - 1);
        const auto step = area.getWidth() / static_cast<float>(values.size());
        if (harmonic) {
            for (std::size_t i = 0; i < values.size(); ++i) {
                const auto bar = juce::Rectangle<float>(static_cast<float>(i) * step + 0.5f, y_of(values[i]), step - 1.0f, area.getBottom() - y_of(values[i]));
                g.setColour(i % 2 ? theme.colors.accent.withAlpha(0.7f) : theme.colors.accent);
                g.fillRect(bar);
            }
        } else {
            juce::Path line;
            for (std::size_t i = 0; i < values.size(); ++i) {
                const juce::Point<float> at((static_cast<float>(i) + 0.5f) * step, y_of(values[i]));
                if (i) line.lineTo(at); else line.startNewSubPath(at);
            }
            g.setColour(theme.colors.accent);
            g.strokePath(line, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved));
        }
        if (drawing || hasKeyboardFocus(false)) {
            const auto x = (static_cast<float>(selected) + 0.5f) * step;
            g.setColour(theme.colors.focus);
            g.drawVerticalLine(juce::roundToInt(x), 1, area.getBottom() - 1);
            const auto value = values[static_cast<std::size_t>(selected)];
            ui::text(g, harmonic ? "Harmonic " + juce::String(selected + 1) + ": " + juce::String(value * value * 100, 1) + " %"
                                 : "Point " + juce::String(selected) + ": " + juce::String(value * 100, 1) + " %",
                     {getWidth() - 180, 4, 172, 16}, theme.colors.ink, 11.5f, false, juce::Justification::centredRight);
        }
        g.setColour(hasKeyboardFocus(false) ? theme.colors.focus : theme.colors.line);
        g.drawRoundedRectangle(area.reduced(0.5f), 3.0f, 1.0f);
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu()) return;
        drawing = true;
        last = e.getPosition();
        put(last);
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (!drawing) return;
        // Fills the places that a fast mouse jumps over.
        const auto from = place_at(last.x), to = place_at(e.x);
        for (int i = from; i != to; i += to > from ? 1 : -1)
            put(i, juce::jmap(static_cast<double>(i - from) / (to - from), value_at(last.y), value_at(e.y)));
        last = e.getPosition();
        put(last);
    }
    void mouseUp(const juce::MouseEvent&) override { finish(); }
    bool keyPressed(const juce::KeyPress& key) override {
        const auto code = key.getKeyCode();
        if (code == juce::KeyPress::escapeKey && drawing) { if (cancelled) cancelled(); return true; }
        if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) {
            const auto step = key.getModifiers().isShiftDown() ? 8 : 1;
            selected = juce::jlimit(0, static_cast<int>(values.size()) - 1, selected + (code == juce::KeyPress::rightKey ? step : -step));
            repaint();
            return true;
        }
        if (code != juce::KeyPress::upKey && code != juce::KeyPress::downKey) return false;
        const auto amount = key.getModifiers().isShiftDown() ? 0.01 : 0.05;
        put(selected, values[static_cast<std::size_t>(selected)] + (code == juce::KeyPress::upKey ? amount : -amount));
        finish();
        return true;
    }
    void focusGained(FocusChangeType) override { repaint(); }
    void focusLost(FocusChangeType) override { repaint(); }

    // Runs with the places that a stroke changed, in order, and all values: points from -1 to 1, harmonics as levels.
    std::function<void(const std::set<int>&, const std::vector<double>&)> stroke;
    std::function<void()> cancelled;

private:
    float y_of(double value) const {
        const auto height = static_cast<double>(getHeight()) - 4;
        return static_cast<float>(2 + (harmonic ? 1 - value : (1 - value) / 2) * height);
    }
    double value_at(int y) const {
        const auto share = 1 - (static_cast<double>(y) - 2) / std::max(1, getHeight() - 4);
        return harmonic ? share : share * 2 - 1;
    }
    int place_at(int x) const {
        return juce::jlimit(0, static_cast<int>(values.size()) - 1, x * static_cast<int>(values.size()) / std::max(1, getWidth()));
    }
    void put(juce::Point<int> at) { put(place_at(at.x), value_at(at.y)); }
    void put(int place, double value) {
        selected = place;
        values[static_cast<std::size_t>(place)] = juce::jlimit(harmonic ? 0.0 : -1.0, 1.0, value);
        changed.insert(place);
        repaint();
    }
    void finish() {
        drawing = false;
        const auto places = std::exchange(changed, {});
        repaint();
        if (!places.empty() && stroke) stroke(places, values);
    }

    ui::Theme& theme;
    std::vector<double> values = std::vector<double>(user_wave_points);
    std::set<int> changed;
    juce::Point<int> last;
    int selected{};
    bool harmonic{}, drawing{};
};

// The drawing area with the choice of the wave, its view and the shapes to start from.
class WaveEditor final : public juce::Component {
public:
    WaveEditor(ui::Theme& appearance, std::function<void(std::vector<DeviceInvocation>)> run)
        : theme(appearance), frame(appearance), canvas(appearance), invoke(std::move(run)) {
        setTitle("User waves");
        addAndMakeVisible(frame);
        for (int i = 0; i < static_cast<int>(max_user_waves); ++i) {
            auto& lamp = *waves.emplace_back(std::make_unique<ui::LampButton>(theme, juce::String(i + 1), "Shows wave " + juce::String(i + 1)));
            lamp.setTitle("Wave " + juce::String(i + 1));
            lamp.onClick = [this, i] { wave = i; refresh(); };
            addAndMakeVisible(lamp);
        }
        const auto view = [this](ui::LampButton& lamp, bool as_harmonics) {
            lamp.setTitle(lamp.getName());
            lamp.onClick = [this, as_harmonics] { harmonics = as_harmonics; refresh(); };
            addAndMakeVisible(lamp);
        };
        view(points_view, false);
        view(harmonics_view, true);
        for (auto* button : {&fewer, &more, &close}) addAndMakeVisible(*button);
        fewer.setTitle("Remove the last wave");
        more.setTitle("Add a wave");
        close.setTitle("Close");
        fewer.onClick = [this] { set_count(static_cast<int>(bank.count) - 1); };
        more.onClick = [this] { set_count(static_cast<int>(bank.count) + 1); };
        close.onClick = [this] { if (closed) closed(); };
        shape.setTitle("Start from a shape");
        shape.setTextWhenNothingSelected("Start from...");
        for (const auto* name : {"Sine", "Triangle", "Saw", "Square"}) shape.addItem(name, shape.getNumItems() + 1);
        shape.onChange = [this] {
            const auto source = shape.getSelectedItemIndex();
            shape.setSelectedId(0, juce::dontSendNotification);
            if (source >= 0) invoke({{"wave-copy", {{"wave", wave}, {"source", source}, {"from", 0}}}});
        };
        addAndMakeVisible(shape);
        addAndMakeVisible(canvas);
        canvas.cancelled = [this] { refresh(); };
        canvas.stroke = [this](const std::set<int>& places, const std::vector<double>& values) { write(places, values); };
    }

    void show(const UserWaveBank& next) {
        bank = next;
        refresh();
    }

    void resized() override {
        frame.setBounds(getLocalBounds());
        frame.panels = {{getLocalBounds(), "User waves"}};
        auto row = getLocalBounds().reduced(8, 0).removeFromTop(26 + 34).withTrimmedTop(30);
        row = row.withHeight(24);
        for (auto& lamp : waves) lamp->setBounds(row.removeFromLeft(44).withTrimmedRight(4));
        fewer.setBounds(row.removeFromLeft(28).withTrimmedRight(4));
        more.setBounds(row.removeFromLeft(28).withTrimmedRight(4));
        row.removeFromLeft(12);
        points_view.setBounds(row.removeFromLeft(86).withTrimmedRight(4));
        harmonics_view.setBounds(row.removeFromLeft(112).withTrimmedRight(4));
        row.removeFromLeft(12);
        shape.setBounds(row.removeFromLeft(130));
        close.setBounds(row.removeFromRight(70));
        canvas.setBounds(getLocalBounds().reduced(8).withTrimmedTop(54));
    }

    std::function<void()> closed;

private:
    void refresh() {
        const auto count = static_cast<int>(bank.count);
        wave = std::min(wave, count - 1);
        for (int i = 0; i < static_cast<int>(waves.size()); ++i) {
            waves[static_cast<std::size_t>(i)]->setEnabled(i < count);
            waves[static_cast<std::size_t>(i)]->setToggleState(i == wave, juce::dontSendNotification);
        }
        fewer.setEnabled(count > 1);
        more.setEnabled(count < static_cast<int>(max_user_waves));
        points_view.setToggleState(!harmonics, juce::dontSendNotification);
        harmonics_view.setToggleState(harmonics, juce::dontSendNotification);
        canvas.show(bank.waves[static_cast<std::size_t>(wave)], harmonics);
    }

    void set_count(int count) { invoke({{"wave-set-count", {{"count", count}}}}); }

    // Writes only what changed, in runs of neighbours of up to eight.
    void write(const std::set<int>& places, const std::vector<double>& values) {
        std::vector<DeviceInvocation> calls;
        for (auto place = places.begin(); place != places.end();) {
            const int first = *place;
            int count = 0;
            std::array<ParameterValue, 8> run;
            run.fill(harmonics ? ParameterValue(0.0) : ParameterValue(std::int32_t{0}));
            for (; place != places.end() && count < 8 && *place == first + count; ++place, ++count) {
                const auto value = values[static_cast<std::size_t>(*place)];
                // Four decimals keep the longest call within the limit of an operation.
                run[static_cast<std::size_t>(count)] = harmonics ? ParameterValue(std::round(value * value * 10'000) / 10'000)
                    : ParameterValue(static_cast<std::int32_t>(std::lround(value * user_wave_point_limit)));
            }
            std::vector<DeviceParameter> arguments{{"wave", wave}, {"first", first}, {"count", count}};
            for (std::size_t i = 0; i < run.size(); ++i) arguments.push_back({(harmonics ? "a" : "p") + std::to_string(i), run[i]});
            calls.push_back({harmonics ? "wave-set-harmonics" : "wave-set-points", std::move(arguments)});
        }
        invoke(std::move(calls));
    }

    ui::Theme& theme;
    ui::ControlPanels frame;
    std::vector<std::unique_ptr<ui::LampButton>> waves;
    juce::TextButton fewer{"-"}, more{"+"}, close{"Close"};
    ui::LampButton points_view{theme, "DRAW", "Draws one cycle of the wave"};
    ui::LampButton harmonics_view{theme, "HARMONICS", "Sets the level of each harmonic"};
    juce::ComboBox shape;
    WaveCanvas canvas;
    std::function<void(std::vector<DeviceInvocation>)> invoke;
    UserWaveBank bank = default_user_wave_bank();
    std::int32_t wave{};
    bool harmonics{};
};

} // namespace kj::native::wave_synth_detail
