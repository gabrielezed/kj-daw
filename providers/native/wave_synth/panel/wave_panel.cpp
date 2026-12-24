#include "wave_panel.hpp"

#include "WaveEditor.hpp"
#include "wave_synth/patch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>

namespace kj::native {
namespace {
using namespace wave_synth_detail;
using ui::ControlLook;

constexpr float two_pi = juce::MathConstants<float>::twoPi;

// A small screen of the panel. It repaints only when its line changes.
class Screen final : public juce::Component {
public:
    explicit Screen(ui::Theme& appearance) : theme(appearance) { setInterceptsMouseClicks(false, false); }
    // `curve` gives the height from -1 to 1 for each place from 0 to 1.
    template <class Curve> void show(Curve curve) {
        std::vector<float> next;
        for (int x = 0; x <= getWidth() - 4; ++x)
            next.push_back(juce::jlimit(-1.0f, 1.0f, curve(static_cast<float>(x) / static_cast<float>(getWidth() - 4))));
        if (next == line_heights) return;
        line_heights = std::move(next);
        repaint();
    }
    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        g.setColour(theme.colors.well);
        g.fillRoundedRectangle(area, 3.0f);
        g.setColour(theme.colors.grid);
        for (int i = 1; i < 4; ++i) g.drawVerticalLine(getWidth() * i / 4, 1, area.getBottom() - 1);
        g.drawHorizontalLine(getHeight() / 2, 1, area.getRight() - 1);
        if (!line_heights.empty()) {
            juce::Path line;
            const auto middle = area.getCentreY(), reach = area.getHeight() / 2 - 4;
            for (std::size_t i = 0; i < line_heights.size(); ++i) {
                const juce::Point<float> at(static_cast<float>(i + 2), middle - line_heights[i] * reach);
                if (i) line.lineTo(at); else line.startNewSubPath(at);
            }
            if (filled) {
                auto shape = line;
                shape.lineTo(area.getRight() - 2, area.getBottom() - 3);
                shape.lineTo(2, area.getBottom() - 3);
                shape.closeSubPath();
                g.setColour(theme.colors.accent.withAlpha(0.16f));
                g.fillPath(shape);
            }
            g.setColour(theme.colors.accent);
            g.strokePath(line, juce::PathStrokeType(1.6f, juce::PathStrokeType::curved));
        }
        g.setColour(theme.colors.line);
        g.drawRoundedRectangle(area.reduced(0.5f), 3.0f, 1.0f);
    }
    bool filled{};

private:
    ui::Theme& theme;
    std::vector<float> line_heights;
};

// Which oscillators move the phase of which, brighter with more depth.
class PhaseMap final : public juce::Component {
public:
    explicit PhaseMap(ui::Theme& appearance) : theme(appearance) { setInterceptsMouseClicks(false, false); }
    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        g.setColour(theme.colors.well);
        g.fillRoundedRectangle(area, 3.0f);
        const auto y = area.getCentreY() + 6;
        const auto centre = [&](int osc) { return juce::Point<float>(area.getWidth() * (0.18f + 0.32f * static_cast<float>(3 - osc)), y); };
        const auto wire = [&](int from, int to, float depth, float lift) {
            juce::Path path;
            const auto a = centre(from), b = centre(to);
            path.startNewSubPath(a);
            path.quadraticTo((a.x + b.x) / 2, y - lift, b.x, b.y);
            const auto share = juce::jlimit(0.0f, 1.0f, std::sqrt(depth / 2));
            g.setColour(theme.colors.line.interpolatedWith(theme.colors.accent, share > 0 ? 0.4f + 0.6f * share : 0));
            g.strokePath(path, juce::PathStrokeType(1.0f + 2.5f * share));
        };
        wire(3, 2, patch.pm_3_2, 0);
        wire(2, 1, patch.pm_2_1, 0);
        wire(3, 1, patch.pm_3_1, 58);
        for (int osc = 1; osc <= 3; ++osc) {
            const auto node = juce::Rectangle<float>(20, 20).withCentre(centre(osc));
            const bool on = patch.osc[static_cast<std::size_t>(osc - 1)].on;
            g.setColour(theme.colors.panel);
            g.fillEllipse(node);
            g.setColour(on ? theme.colors.accent : theme.colors.line);
            g.drawEllipse(node, 1.5f);
            ui::text(g, juce::String(osc), node.toNearestInt(), on ? theme.colors.ink : theme.colors.muted, 11, true, juce::Justification::centred);
        }
        g.setColour(theme.colors.line);
        g.drawRoundedRectangle(area.reduced(0.5f), 3.0f, 1.0f);
    }
    void show(const Patch& next) {
        const auto drawn = [](const Patch& of) { return std::tuple(of.pm_3_2, of.pm_3_1, of.pm_2_1, of.osc[0].on, of.osc[1].on, of.osc[2].on); };
        const bool changed = drawn(patch) != drawn(next);
        patch = next;
        if (changed) repaint();
    }

private:
    ui::Theme& theme;
    Patch patch;
};

float triangle_at(float cycle) { return cycle < 0.25f ? 4 * cycle : cycle < 0.75f ? 2 - 4 * cycle : 4 * cycle - 4; }

float lfo_at(LfoWave wave, float cycles) {
    const auto whole = std::floor(cycles), phase = cycles - whole;
    switch (wave) {
    case LfoWave::sine: return std::sin(two_pi * phase);
    case LfoWave::triangle: return triangle_at(phase);
    case LfoWave::ramp_up: return 2 * phase - 1;
    case LfoWave::ramp_down: return 1 - 2 * phase;
    case LfoWave::square: return phase < 0.5f ? 1.0f : -1.0f;
    default: {
        constexpr std::array steps{0.3f, -0.7f, 0.85f, -0.15f, 0.55f};
        return steps[static_cast<std::size_t>(whole) % steps.size()];
    }
    }
}

// The response of the filter in dB.
float filter_db(const FilterPatch& filter, float hz) {
    if (filter.type == FilterType::off) return 0;
    const auto w = static_cast<double>(hz) / filter.cutoff_hz, w2 = w * w;
    const auto gain = [&](double q, double numerator) { return numerator / std::sqrt((1 - w2) * (1 - w2) + w2 / (q * q)); };
    const double q = resonance_to_q(filter.resonance);
    double level = 0;
    switch (filter.type) {
    case FilterType::low_12: level = gain(q, 1); break;
    case FilterType::low_24: level = gain(q, 1) * gain(0.54, 1); break;
    case FilterType::band_12: level = gain(q, w / q); break;
    case FilterType::high_12: level = gain(q, w2); break;
    default: level = gain(q, std::abs(1 - w2)); break;
    }
    return static_cast<float>(20 * std::log10(std::max(level, 1e-6)));
}

class WavePanel final : public ui::DevicePanel, private juce::Timer {
public:
    explicit WavePanel(ui::DevicePanelHost owner)
        : host(std::move(owner)), theme(host.theme), frames(theme), filter_screen(theme), phase_map(theme), waves(theme, host.invoke) {
        setTitle("Wave Synth panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);
        for (int i = 0; i < 3; ++i) oscillator(i, i * (osc_width + gap), 0);
        phase_modulation(0, second);
        sub_and_noise(214, second);
        filter(586, second);
        envelope(0, "Amp", "amp", 0, third);
        envelope(1, "Env 2", "env2", 196, third);
        envelope(2, "Env 3", "env3", 392, third);
        lfo(0, 588, third);
        lfo(1, 798, third);
        matrix(0, fourth);
        voice(648, fourth);
        addChildComponent(waves);
        waves.setBounds(0, second, width, fourth - gap - second);
        waves.closed = [this] { edit_waves(false); };
        setSize(width, fourth + 180);
        frames.setBounds(getLocalBounds());
    }

    void show(const DeviceState& next) override {
        if (!shown_waves || state.opaque != next.opaque) {
            bank = decode_user_waves(next.opaque);
            for (std::size_t i = 0; i < bank.count; ++i) cycles[i] = user_wave_as_points(bank.waves[i]);
            shown_waves = true;
        }
        waves.show(bank); // Also ends a stroke that the project overtook.
        state = next;
        stopTimer();
        update();
    }

    void hear(std::string_view parameter, const ParameterValue& value) override {
        for (auto& item : state.parameters)
            if (item.id == parameter) item.value = value;
        if (!isTimerRunning()) startTimer(33); // At most 30 repaints a second.
    }

    void paintOverChildren(juce::Graphics& g) override {
        for (const auto& caption : captions) {
            if (!caption.control->isVisible()) continue;
            ui::text(g, caption.name, caption.area, theme.colors.muted.withMultipliedAlpha(caption.control->getAlpha()), 10.5f, false, caption.align);
        }
        for (int slot = 0; slot < static_cast<int>(mod_slot_count); ++slot) {
            const auto lamp = juce::Rectangle<float>(8, 8).withCentre(slot_area(slot).removeFromLeft(14).getCentre().toFloat());
            g.setColour(lit[static_cast<std::size_t>(slot)] ? theme.colors.accent.brighter(0.3f) : theme.colors.backdrop);
            g.fillEllipse(lamp);
            g.setColour(theme.colors.line);
            g.drawEllipse(lamp, 1.0f);
        }
    }

private:
    static constexpr int width = 1000, gap = 8, header = ui::ControlPanels::header, cell = 62, cell_height = 74,
                         osc_width = 328, second = 236, third = 406, fourth = 592;

    struct Caption { juce::Component* control; juce::String name; juce::Rectangle<int> area; juce::Justification align; float strength{-1}; };
    struct Placed { const ParameterDescriptor* descriptor; juce::Component* control; };

    ui::DevicePanelHost host;
    ui::Theme& theme;
    ui::ControlPanels frames;
    std::array<std::unique_ptr<Screen>, 3> osc_screens, env_screens;
    std::array<std::unique_ptr<Screen>, 2> lfo_screens;
    Screen filter_screen;
    PhaseMap phase_map;
    std::array<std::unique_ptr<ui::LampButton>, 3> draw_buttons;
    WaveEditor waves;
    std::vector<Placed> placed;
    std::vector<Caption> captions;
    DeviceState state;
    Patch patch;
    UserWaveBank bank;
    std::array<std::array<std::int16_t, user_wave_points>, max_user_waves> cycles{};
    std::array<bool, mod_slot_count> lit{};
    bool shown_waves{};

    juce::Component& control(const std::string& id, ControlLook look = ControlLook::standard) {
        auto& made = host.control(id, look);
        addAndMakeVisible(made);
        placed.push_back({&*std::ranges::find(host.provider.parameters, id, &ParameterDescriptor::id), &made});
        return made;
    }
    void caption(juce::Component& control, juce::String name, juce::Rectangle<int> area,
                 juce::Justification align = juce::Justification::centred) {
        captions.push_back({&control, std::move(name), area, align});
    }
    void frame(int x, int y, int w, int h, const juce::String& name) { frames.panels.push_back({{x, y, w, h}, name}); }
    void knob(const std::string& id, const juce::String& name, int x, int y, int w = cell) {
        auto& made = control(id);
        made.setBounds(x + 1, y, w - 2, cell_height - 14);
        caption(made, name, {x, y + cell_height - 15, w, 14});
    }
    void menu(const std::string& id, juce::Rectangle<int> area) { control(id).setBounds(area); }
    void lamp(const std::string& id, juce::Rectangle<int> area) { control(id).setBounds(area); }
    template <class Screens> Screen& screen(Screens& screens, int index, juce::Rectangle<int> area) {
        auto& made = screens[static_cast<std::size_t>(index)] = std::make_unique<Screen>(theme);
        addAndMakeVisible(*made);
        made->setBounds(area);
        return *made;
    }

    void oscillator(int index, int x, int y) {
        const auto number = juce::String(index + 1);
        const auto id = "osc" + std::to_string(index + 1) + "-";
        frame(x, y, osc_width, 228, "Osc " + number);
        lamp(id + "on", {x + osc_width - 28, y + 2, 24, 22});
        menu(id + "wave", {x + osc_width - 134, y + 2, 102, 22});
        auto& draw = draw_buttons[static_cast<std::size_t>(index)] =
            std::make_unique<ui::LampButton>(theme, "DRAW", "Opens the user waves, which all oscillators share");
        draw->setTitle("Draw waves of oscillator " + number);
        draw->setBounds(x + osc_width - 200, y + 2, 62, 22);
        draw->onClick = [this] { edit_waves(!waves.isVisible()); };
        addChildComponent(*draw);
        screen(osc_screens, index, {x + 8, y + 31, osc_width - 16, 43});
        int cx = x + 9;
        const auto next = [&cx] { return std::exchange(cx, cx + cell); };
        knob(id + "level", "Level", next(), y + 78);
        // The knob of the shape is the pulse width or the place among the user waves.
        knob(id + "width", "Width", cx, y + 78);
        knob(id + "position", "Position", next(), y + 78);
        knob(id + "coarse", "Coarse", next(), y + 78);
        knob(id + "fine", "Fine", next(), y + 78);
        knob(id + "pan", "Pan", next(), y + 78);
        cx = x + 9;
        knob(id + "unison", "Unison", next(), y + 152);
        knob(id + "detune", "Detune", next(), y + 152);
        knob(id + "spread", "Spread", next(), y + 152);
        knob(id + "phase", "Phase", next(), y + 152);
        lamp_with_caption(id + "free", "Free", cx, y + 152);
    }
    void lamp_with_caption(const std::string& id, const juce::String& name, int x, int y) {
        auto& made = control(id);
        made.setBounds(x + 16, y + 9, cell - 32, 28);
        caption(made, name, {x, y + cell_height - 15, cell, 14});
    }

    void phase_modulation(int x, int y) {
        frame(x, y, 206, 162, "Phase mod");
        addAndMakeVisible(phase_map);
        phase_map.setBounds(x + 8, y + 31, 190, 50);
        knob("pm-3-2", "3 to 2", x + 10, y + 86);
        knob("pm-3-1", "3 to 1", x + 72, y + 86);
        knob("pm-2-1", "2 to 1", x + 134, y + 86);
    }

    void sub_and_noise(int x, int y) {
        frame(x, y, 364, 162, "Sub and noise");
        const auto labelled = [&](const std::string& id, const juce::String& name, int at, int w) {
            auto& made = control(id);
            made.setBounds(at, y + 48, w, 24);
            caption(made, name, {at, y + 32, w, 14}, juce::Justification::centredLeft);
        };
        labelled("sub-wave", "Sub wave", x + 12, 104);
        labelled("sub-octave", "Sub octave", x + 124, 92);
        auto& direct = control("sub-direct");
        direct.setBounds(x + 236, y + 48, 28, 24);
        caption(direct, "Sub skips the filter", {x + 226, y + 32, 130, 14}, juce::Justification::centredLeft);
        knob("sub-level", "Sub level", x + 30, y + 86, 80);
        knob("noise-level", "Noise level", x + 142, y + 86, 80);
        knob("noise-color", "Noise color", x + 254, y + 86, 80);
    }

    void filter(int x, int y) {
        frame(x, y, 414, 162, "Filter");
        menu("filter-type", {x + 414 - 108, y + 2, 102, 22});
        filter_screen.filled = true;
        addAndMakeVisible(filter_screen);
        filter_screen.setBounds(x + 8, y + 31, 398, 50);
        int cx = x + 12;
        for (const auto& [id, name] : {std::pair{"filter-cutoff", "Cutoff"}, {"filter-resonance", "Resonance"}, {"filter-drive", "Drive"},
                                       {"filter-key", "Key"}, {"filter-envelope", "Env 2"}})
            knob(id, name, std::exchange(cx, cx + 78), y + 86, 78);
    }

    void envelope(int index, const juce::String& name, const std::string& id, int x, int y) {
        frame(x, y, 188, 178, name);
        screen(env_screens, index, {x + 8, y + 31, 172, 36}).filled = true;
        int cx = x + 6;
        for (const auto& [stage, label] : {std::pair{"-attack", "A"}, {"-decay", "D"}, {"-sustain", "S"}, {"-release", "R"}}) {
            auto& fader = control(id + stage, ControlLook::fader);
            fader.setBounds(cx, y + 72, 44, 90);
            caption(fader, label, {cx, y + 161, 44, 14});
            cx += 44;
        }
    }

    void lfo(int index, int x, int y) {
        const auto id = "lfo" + std::to_string(index + 1) + "-";
        frame(x, y, 202, 178, "LFO " + juce::String(index + 1));
        lamp(id + "sync", {x + 174, y + 2, 24, 22});
        caption(*placed.back().control, "Sync", {x + 130, y + 6, 42, 14}, juce::Justification::centredRight);
        menu(id + "wave", {x + 8, y + 31, 90, 24});
        menu(id + "scope", {x + 104, y + 31, 90, 24});
        screen(lfo_screens, index, {x + 8, y + 60, 186, 36});
        knob(id + "rate", "Rate", x + 17, y + 101);
        auto& division = control(id + "division");
        division.setBounds(x + 8, y + 118, 80, 24);
        caption(division, "Length", {x + 8, y + 160, 80, 14});
        knob(id + "phase", "Phase", x + 88, y + 101, 54);
        knob(id + "fade", "Fade in", x + 142, y + 101, 54);
    }

    static juce::Rectangle<int> slot_area(int slot) {
        return {10 + (slot / 4) * 316, fourth + header + 4 + (slot % 4) * 37, 304, 33};
    }
    bool routed(int slot) const {
        const auto& route = patch.mod[static_cast<std::size_t>(slot)];
        return route.source != ModSource::off && route.amount != 0;
    }
    void matrix(int x, int y) {
        frame(x, y, 640, 180, "Matrix");
        for (int slot = 0; slot < static_cast<int>(mod_slot_count); ++slot) {
            const auto id = "mod" + std::to_string(slot + 1) + "-";
            auto row = slot_area(slot).withTrimmedLeft(18);
            menu(id + "source", row.removeFromLeft(90).withSizeKeepingCentre(90, 24));
            row.removeFromLeft(4);
            menu(id + "target", row.removeFromLeft(108).withSizeKeepingCentre(108, 24));
            row.removeFromLeft(2);
            control(id + "amount", ControlLook::compact).setBounds(row);
        }
    }

    void voice(int x, int y) {
        frame(x, y, 352, 180, "Voice");
        menu("play-mode", {x + 352 - 108, y + 2, 102, 22});
        int cx = x + 8;
        for (const auto& [id, name] : {std::pair{"level", "Level"}, {"amp-velocity", "Velocity"}, {"tune", "Tune"}, {"bend-range", "Bend range"}})
            knob(id, name, std::exchange(cx, cx + 84), y + 29, 84);
        cx = x + 8;
        for (const auto& [id, name] : {std::pair{"voices", "Voices"}, {"glide", "Glide"}})
            knob(id, name, std::exchange(cx, cx + 84), y + 104, 84);
    }

    void edit_waves(bool open) {
        waves.setVisible(open);
        if (open) waves.toFront(false);
        // What the drawing area covers takes no keyboard focus.
        for (const auto& item : placed)
            if (waves.getBounds().contains(item.control->getBounds())) item.control->setVisible(!open);
        update();
        repaint();
    }

    void timerCallback() override {
        stopTimer();
        update();
    }

    float cycle_at(const OscPatch& osc, float phase) const {
        switch (osc.wave) {
        case WaveShape::sine: return std::sin(two_pi * phase);
        case WaveShape::triangle: return triangle_at(phase);
        case WaveShape::saw: return 1 - 2 * phase;
        case WaveShape::pulse: return phase < osc.width ? 0.85f : -0.85f;
        default: break;
        }
        const auto place = osc.position * static_cast<float>(bank.count - 1);
        const auto low = std::min(static_cast<std::size_t>(place), bank.count - 1), high = std::min(low + 1, bank.count - 1);
        const auto index = std::min(static_cast<std::size_t>(phase * user_wave_points), user_wave_points - 1);
        return std::lerp(static_cast<float>(cycles[low][index]), static_cast<float>(cycles[high][index]), place - static_cast<float>(low)) /
               static_cast<float>(user_wave_point_limit);
    }

    // Shows `state` on the screens, dims what has no effect and draws the reach of the modulation.
    void update() {
        patch = patch_from_state(state);
        for (std::size_t i = 0; i < osc_count; ++i) {
            const auto osc = patch.osc[i];
            const bool drawn = osc.wave == WaveShape::user;
            osc_screens[i]->show([&](float at) { return cycle_at(osc, at) * 0.95f; });
            osc_screens[i]->setAlpha(osc.on ? 1.0f : 0.4f);
            draw_buttons[i]->setVisible(drawn);
            draw_buttons[i]->setToggleState(waves.isVisible(), juce::dontSendNotification);
            const auto id = "osc" + std::to_string(i + 1);
            find(id + "-width")->setVisible(!drawn);
            find(id + "-position")->setVisible(drawn);
        }
        filter_screen.show([&](float at) {
            return (filter_db(patch.filter, 20 * std::pow(1000.0f, at)) + 12) / 36; // From +24 to -48 dB
        });
        phase_map.show(patch);
        for (std::size_t i = 0; i < env_screens.size(); ++i) {
            const auto env = i == 0 ? patch.amp : i == 1 ? patch.env2 : patch.env3;
            env_screens[i]->show([&](float at) {
                const auto part = [](float ms) { return 0.02f + 0.23f * std::sqrt(ms / 10'000); };
                const auto attack = part(env.attack_ms), decay = part(env.decay_ms), release = part(env.release_ms);
                constexpr float held = 0.7f;
                const auto fall = [](float x) { return std::exp(-4 * x); };
                float level = 0;
                if (at < attack) level = at / attack;
                else if (at < held) level = env.sustain + (1 - env.sustain) * (at < attack + decay ? fall((at - attack) / decay) : 0);
                else level = env.sustain * (at < held + release ? fall((at - held) / release) : 0);
                return level * 2 - 1;
            });
        }
        for (std::size_t i = 0; i < lfo_count; ++i) {
            const auto lfo = patch.lfo[i];
            lfo_screens[i]->show([&](float at) { return lfo_at(lfo.wave, 2 * at + lfo.phase) * 0.9f; });
            const auto id = "lfo" + std::to_string(i + 1);
            find(id + "-rate")->setVisible(!lfo.sync && !waves.isVisible());
            find(id + "-division")->setVisible(lfo.sync && !waves.isVisible());
        }
        for (const auto& item : placed) item.control->setAlpha(acts(*item.descriptor) ? 1.0f : 0.4f);
        reach();
        // The captions and the lamps of the matrix are drawn here, beside their controls.
        for (auto& caption : captions) {
            const auto strength = caption.control->isVisible() ? caption.control->getAlpha() : 0.0f;
            if (std::exchange(caption.strength, strength) != strength) repaint(caption.area);
        }
        for (int slot = 0; slot < static_cast<int>(mod_slot_count); ++slot)
            if (std::exchange(lit[static_cast<std::size_t>(slot)], routed(slot)) != routed(slot)) repaint(slot_area(slot).removeFromLeft(14));
    }

    juce::Component* find(const std::string& id) const {
        const auto found = std::ranges::find_if(placed, [&](const auto& item) { return item.descriptor->id == id; });
        return found->control;
    }

    bool acts(const ParameterDescriptor& descriptor) const {
        return std::ranges::all_of(descriptor.active_when, [&](const ParameterCondition& condition) {
            const auto* value = device_value(state, condition.parameter);
            return value && std::ranges::any_of(condition.values, [&](std::int32_t allowed) {
                return std::visit([&](auto item) { return static_cast<double>(item) == allowed; }, *value);
            });
        });
    }

    // The outer arc of a knob: from the lowest to the highest place that the matrix can move it to.
    void reach() {
        struct Range { float low{}, high{}; };
        std::array<Range, 20> ranges{};
        for (const auto& slot : patch.mod) {
            if (slot.source == ModSource::off) continue;
            const bool both = slot.source == ModSource::lfo1 || slot.source == ModSource::lfo2 || slot.source == ModSource::key ||
                              slot.source == ModSource::random;
            auto& range = ranges[static_cast<std::size_t>(slot.target)];
            range.low += both ? -std::abs(slot.amount) : std::min(0.0f, slot.amount);
            range.high += both ? std::abs(slot.amount) : std::max(0.0f, slot.amount);
        }
        const auto on = [&](ModTarget target) { return ranges[static_cast<std::size_t>(target)]; };
        // `move` gives the value in the unit of the knob after a modulation.
        const auto arc = [&](const std::string& id, Range range, auto move) {
            auto* knob = dynamic_cast<juce::Slider*>(find(id));
            if (!knob) return;
            auto& properties = knob->getProperties();
            const auto before = std::pair(properties[ui::Theme::modulation_low], properties[ui::Theme::modulation_high]);
            if (range.low == 0 && range.high == 0) {
                properties.remove(ui::Theme::modulation_low);
                properties.remove(ui::Theme::modulation_high);
            } else {
                const auto place = [&](float amount) { return knob->valueToProportionOfLength(juce::jlimit(knob->getMinimum(), knob->getMaximum(), static_cast<double>(move(amount)))); };
                properties.set(ui::Theme::modulation_low, place(range.low));
                properties.set(ui::Theme::modulation_high, place(range.high));
            }
            if (before != std::pair(properties[ui::Theme::modulation_low], properties[ui::Theme::modulation_high])) knob->repaint();
        };
        const auto amplitude = [](float level) { return 100 * std::sqrt(juce::jlimit(0.0f, 1.0f, level)); };
        const auto depth = [](float cycles) { return 100 * std::sqrt(juce::jlimit(0.0f, 1.0f, cycles / 2)); };
        for (std::size_t i = 0; i < osc_count; ++i) {
            const auto& osc = patch.osc[i];
            const auto id = "osc" + std::to_string(i + 1);
            const auto shape = ranges[static_cast<std::size_t>(ModTarget::osc1_shape) + i];
            arc(id + "-level", ranges[static_cast<std::size_t>(ModTarget::osc1_level) + i], [&](float amount) { return amplitude(osc.level + amount); });
            arc(id + "-width", osc.wave == WaveShape::pulse ? shape : Range{}, [&](float amount) { return 100 * (osc.width + amount); });
            arc(id + "-position", shape, [&](float amount) { return 100 * (osc.position + amount); });
            arc(id + "-coarse", ranges[static_cast<std::size_t>(ModTarget::osc1_pitch) + i], [&](float amount) { return static_cast<float>(osc.coarse) + 24 * amount; });
            arc(id + "-detune", on(ModTarget::all_detune), [&](float amount) { return osc.detune + 100 * amount; });
        }
        arc("pm-3-2", on(ModTarget::pm_3_2), [&](float amount) { return depth(patch.pm_3_2 + 2 * amount); });
        arc("pm-3-1", on(ModTarget::pm_3_1), [&](float amount) { return depth(patch.pm_3_1 + 2 * amount); });
        arc("pm-2-1", on(ModTarget::pm_2_1), [&](float amount) { return depth(patch.pm_2_1 + 2 * amount); });
        // Envelope 2 moves the cutoff through its own knob as well.
        auto cutoff = on(ModTarget::filter_cutoff);
        cutoff.low += std::min(0.0f, patch.filter.env_st / 60);
        cutoff.high += std::max(0.0f, patch.filter.env_st / 60);
        arc("filter-cutoff", cutoff, [&](float amount) { return patch.filter.cutoff_hz * std::exp2(60 * amount / 12); });
        arc("filter-resonance", on(ModTarget::filter_resonance), [&](float amount) { return 100 * (patch.filter.resonance + amount); });
        for (std::size_t i = 0; i < lfo_count; ++i)
            arc("lfo" + std::to_string(i + 1) + "-rate", ranges[static_cast<std::size_t>(ModTarget::lfo1_rate) + i],
                [&](float amount) { return patch.lfo[i].rate_hz * std::exp2(4 * amount); });
        arc("level", on(ModTarget::amplitude), [&](float amount) { return patch.level_db + 20 * std::log10(std::max(1e-4f, 1 + amount)); });
    }
};

} // namespace

std::unique_ptr<ui::DevicePanel> make_wave_synth_panel(ui::DevicePanelHost host) { return std::make_unique<WavePanel>(std::move(host)); }

} // namespace kj::native
