#include "drum_panel.hpp"

#include "drum/parameters.hpp"
#include "drum/tuning.hpp"
#include "panel/level_screens.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace kj::native {
namespace {
using namespace drumming;
using ui::ControlLook;

struct Source { Id level, decay; const char* name; };
constexpr std::array sources{Source{tone_level, tone_decay, "Tone"}, Source{noise_level, noise_decay, "Noise"},
                             Source{metal_level, metal_decay, "Metal"}, Source{sample_level, sample_decay, "Sample"}};
juce::Colour source_colour(const ui::Theme& theme, std::size_t source) {
    return source == 0 ? theme.colors.accent : ui::track_colour(std::array<std::uint64_t, 3>{1, 3, 4}[source - 1]);
}

// The level of each source over time, and the pitch of the tone.
class HitScreen final : public juce::Component {
public:
    explicit HitScreen(ui::Theme& appearance) : theme(appearance) { setInterceptsMouseClicks(false, false); }
    void show(const Values& next) {
        if (values == next) return;
        values = next;
        repaint();
    }
    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        const juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(getLocalBounds());
        well(g, theme, area);
        const auto bursts = (values[noise_bursts] - 1) * values[noise_spacing];
        double length = 60;
        for (const auto& source : sources)
            if (values[source.level] > 0 && values[source.decay] < whole_sample) length = std::max(length, .7 * std::min(values[source.decay], 3'000.) + (source.level == noise_level ? bursts : 0));
        const auto bottom = area.getBottom() - 15;
        const auto step = std::pow(10., std::floor(std::log10(length / 2)));
        const auto grid = length / step > 6 ? 2 * step : step;
        for (auto time = grid; time < length; time += grid) {
            const auto x = static_cast<float>(time / length) * area.getWidth();
            g.setColour(theme.colors.grid);
            g.drawVerticalLine(juce::roundToInt(x), 1, bottom);
            ui::text(g, time >= 1'000 ? juce::String(time / 1'000, 1) + " s" : juce::String(juce::roundToInt(time)) + " ms",
                     {juce::roundToInt(x) - 30, juce::roundToInt(bottom), 60, 14}, theme.colors.muted, 10, false, juce::Justification::centred);
        }
        g.setColour(theme.colors.line);
        g.drawHorizontalLine(juce::roundToInt(bottom), 1, area.getRight() - 1);
        int legend = 10;
        for (std::size_t s = 0; s < sources.size(); ++s) {
            const auto peak = values[sources[s].level] * values[sources[s].level] / 10'000;
            if (peak <= 0) continue;
            juce::Path shape;
            shape.startNewSubPath(0, bottom);
            for (int x = 0; x <= getWidth(); ++x) {
                const auto time = length * x / getWidth();
                shape.lineTo(static_cast<float>(x), bottom - static_cast<float>(peak * fall(s, time, bursts)) * (bottom - 8));
            }
            shape.lineTo(area.getRight(), bottom);
            shape.closeSubPath();
            const auto colour = source_colour(theme, s);
            g.setColour(colour.withAlpha(.22f));
            g.fillPath(shape);
            g.setColour(colour.withAlpha(.9f));
            g.strokePath(shape, juce::PathStrokeType(1.2f));
            const auto name = juce::String(sources[s].name);
            ui::text(g, name, {getWidth() - 62, legend, 54, 13}, colour, 10.5f, true, juce::Justification::centredRight);
            legend += 14;
        }
        if (values[tone_level] > 0) { // From 20 Hz to 20 kHz
            juce::Path line;
            for (int x = 0; x <= getWidth(); ++x) {
                const auto time = length * x / getWidth();
                const auto pitch = values[tone_pitch] * std::exp2(values[tone_sweep] / 12 * std::pow(10., -3 * time / values[tone_sweep_time]));
                const auto y = bottom - static_cast<float>(std::clamp(std::log(pitch / 20) / std::log(1'000.), 0., 1.)) * (bottom - 6);
                if (x) line.lineTo(static_cast<float>(x), y);
                else line.startNewSubPath(0, y);
            }
            g.setColour(theme.colors.focus);
            g.strokePath(line, juce::PathStrokeType(1.6f));
            ui::text(g, "Pitch", {getWidth() - 62, legend, 54, 13}, theme.colors.focus, 10.5f, true, juce::Justification::centredRight);
        }
        rim(g, theme, area);
    }

private:
    ui::Theme& theme;
    Values values{};

    double fall(std::size_t source, double time, double bursts) const {
        if (source == 1 && time < bursts) return std::exp(-5 * std::fmod(time, values[noise_spacing]) / values[noise_spacing]);
        if (source == 1) time -= bursts;
        const auto decay = values[sources[source].decay];
        return decay >= whole_sample ? 1. : std::pow(10., -3 * time / decay);
    }
};

// Plays the drum. The place of the click sets how hard: the top is full force.
class HitPad final : public juce::Button {
public:
    explicit HitPad(ui::Theme& appearance) : Button("Hit"), theme(appearance) {
        setTitle("Hit");
        setTooltip("Play the drum. Lower on the pad is softer");
        setWantsKeyboardFocus(true);
        setTriggeredOnMouseDown(true);
    }
    unsigned velocity() const { return force; }
    void mouseDown(const juce::MouseEvent& event) override {
        force = static_cast<unsigned>(juce::jlimit(1, 127, juce::roundToInt(127.f * (1.15f - 1.1f * event.position.y / static_cast<float>(getHeight())))));
        juce::Button::mouseDown(event);
        force = 100; // For the keyboard.
    }
    void paintButton(juce::Graphics& g, bool hover, bool down) override {
        const auto area = getLocalBounds().toFloat().reduced(2);
        const auto face = theme.colors.panel.interpolatedWith(theme.colors.ink, down ? .22f : hover ? .16f : .1f);
        g.setColour(theme.colors.backdrop);
        g.fillRoundedRectangle(area.expanded(1), 7);
        g.setGradientFill(juce::ColourGradient(face.brighter(.12f), 0, area.getY(), face.darker(.25f), 0, area.getBottom(), false));
        g.fillRoundedRectangle(area, 6);
        g.setColour(down ? theme.colors.accent : hasKeyboardFocus(false) ? theme.colors.focus : theme.colors.line);
        g.drawRoundedRectangle(area.reduced(.5f), 6, down ? 2.f : 1.f);
        ui::text(g, "HIT", getLocalBounds(), down ? theme.colors.accent : theme.colors.ink, 15, true, juce::Justification::centred);
    }

private:
    ui::Theme& theme;
    unsigned force{100};
};

class DrumPanel final : public ui::DevicePanel {
public:
    explicit DrumPanel(ui::DevicePanelHost owner) : host(std::move(owner)), theme(host.theme), frames(theme), screen(theme), pad(theme) {
        setTitle("Drum panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);

        frame(0, 0, 520, top, "Drum");
        addAndMakeVisible(screen);
        screen.setBounds(8, 33, 400, top - 41);
        addAndMakeVisible(pad);
        pad.setBounds(416, 33, 96, top - 41);
        pad.onClick = [this] { if (host.play) host.play(pad.velocity()); };
        frame(528, 0, 272, top, "Shape");
        knobs(536, 8, {{drive, "Drive"}, {low_cut, "Low cut"}, {high_cut, "High cut"}}, 85);
        frame(808, 0, width - 808, top + gap + body, "Level");
        captions.push_back({&place(level, {818, 34, 72, top + gap + body - 62}, ControlLook::fader), "Level", {808, top + gap + body - 22, 92, 14}});

        const auto second = top + gap;
        frame(0, second, 316, body, "Tone");
        knobs(6, second, {{tone_level, "Level"}, {tone_pitch, "Pitch"}, {tone_sweep, "Sweep"}, {tone_sweep_time, "Sweep time"}});
        knobs(6, second + line, {{tone_decay, "Decay"}, {tone_second, "Second"}, {tone_ratio, "Ratio"}, {tone_click, "Click"}});
        addAndMakeVisible(tune);
        tune.setTitle("Tune to Key");
        tune.setBounds(192, second + 2, 96, 22);
        tune.onClick = [this] { choose_key(); };
        frame(324, second, 316, body, "Noise");
        knobs(330, second, {{noise_level, "Level"}, {noise_cutoff, "Cutoff"}, {noise_resonance, "Resonance"}, {noise_decay, "Decay"}});
        menu(noise_filter, "Filter", {340, second + line + 48, 132, 24});
        knobs(330 + 2 * cell, second + line, {{noise_bursts, "Bursts"}, {noise_spacing, "Spacing"}});
        frame(648, second, 152, body, "Metal");
        knobs(648, second, {{metal_level, "Level"}, {metal_pitch, "Pitch"}});
        knobs(648, second + line, {{metal_decay, "Decay"}, {metal_cutoff, "Cutoff"}});

        const auto third = second + body + gap;
        frame(0, third, width, row + 12, "Sample");
        if (host.source) {
            const auto source = host.source(sample_binding);
            addAndMakeVisible(source.picker);
            source.picker.setBounds(112, third + 2, 248, 22);
            addAndMakeVisible(source.waveform);
            source.waveform.setBounds(8, third + 33, 400, row - 29);
        }
        knobs(416, third + 6, {{sample_level, "Level"}, {sample_start, "Start"}, {sample_end, "End"}, {sample_pitch, "Pitch"}, {sample_decay, "Decay"}});
        lamp(sample_reverse, "Reverse", 416 + 5 * cell + 12, third + 6);

        const auto fourth = third + row + 12 + gap;
        frame(0, fourth, width, row, "Play");
        menu(play, "Note", {14, fourth + 48, 110, 24});
        knobs(160, fourth, {{release, "Release"}});
        lamp(overlap, "Overlap", 164 + cell, fourth);
        knobs(384, fourth, {{velocity, "Velocity"}, {velocity_tone, "Vel. tone"}, {vary, "Vary"}});
        lamp(follow_keyboard, "Keys", 704, fourth);
        knobs(776, fourth, {{root, "Root"}});
        setSize(width, fourth + row);
        frames.setBounds(getLocalBounds());
    }

    void show(const DeviceState& next) override {
        state = next;
        update();
    }
    void hear(std::string_view parameter, const ParameterValue& value) override {
        for (auto& item : state.parameters)
            if (item.id == parameter) item.value = value;
        update();
    }
    void paintOverChildren(juce::Graphics& g) override {
        for (const auto& caption : captions)
            ui::text(g, caption.name, caption.area, theme.colors.muted.withMultipliedAlpha(caption.control->getAlpha()), 10.5f, false, juce::Justification::centred);
        // A lamp for each source that sounds.
        for (std::size_t s = 0; s < lamps.size(); ++s) {
            const auto dot = lamps[s].toFloat();
            const bool lit = values[sources[s].level] > 0;
            if (lit) {
                g.setColour(source_colour(theme, s).withAlpha(.3f));
                g.fillEllipse(dot.expanded(3));
            }
            g.setColour(lit ? source_colour(theme, s).brighter(.3f) : theme.colors.backdrop);
            g.fillEllipse(dot);
        }
    }

private:
    static constexpr int width = 900, gap = 8, cell = 76, line = 94, row = 122, top = 150, body = 26 + 2 * line;
    inline static const std::array lamps{juce::Rectangle<int>{298, top + gap + 10, 7, 7}, juce::Rectangle<int>{622, top + gap + 10, 7, 7},
                                      juce::Rectangle<int>{782, top + gap + 10, 7, 7}, juce::Rectangle<int>{882, top + body + 2 * gap + 10, 7, 7}};
    struct Caption { juce::Component* control; juce::String name; juce::Rectangle<int> area; };
    struct Placed { std::size_t parameter; juce::Component* control; };
    struct Named { Id id; const char* name; };

    ui::DevicePanelHost host;
    ui::Theme& theme;
    ui::ControlPanels frames;
    HitScreen screen;
    HitPad pad;
    juce::TextButton tune{"Tune to Key"};
    std::vector<Placed> placed;
    std::vector<Caption> captions;
    DeviceState state;
    Values values{};

    void frame(int x, int y, int w, int h, const juce::String& name) { frames.panels.push_back({{x, y, w, h}, name}); }
    juce::Component& place(Id id, juce::Rectangle<int> area, ControlLook look = ControlLook::standard) {
        auto& made = host.control(parameters[id].id, look);
        addAndMakeVisible(made);
        made.setBounds(area);
        placed.push_back({id, &made});
        return made;
    }
    void knobs(int x, int y, std::initializer_list<Named> list, int width_of_one = cell) {
        for (const auto& [id, name] : list) {
            captions.push_back({&place(id, {x + 2, y + 31, width_of_one - 4, 70}), name, {x, y + 102, width_of_one, 14}});
            x += width_of_one;
        }
    }
    void lamp(Id id, const juce::String& name, int x, int y) { captions.push_back({&place(id, {x + 12, y + 46, 32, 28}), name, {x, y + 102, 56, 14}}); }
    void menu(Id id, const juce::String& name, juce::Rectangle<int> area) {
        captions.push_back({&place(id, area), name, area.translated(0, -15).withHeight(14)});
    }

    // Each key with the note that the tone would move to, and by how much.
    void choose_key() {
        const auto& keys = key_arguments().front().choices;
        juce::PopupMenu menu;
        menu.setLookAndFeel(&theme);
        menu.addSectionHeader("Key of the song");
        for (const auto& key : keys) {
            const auto tuning = tuning_for(values, key.value);
            if (!tuning) return;
            const auto cents = juce::roundToInt(tuning->cents);
            const auto name = juce::String(std::string(keys[static_cast<std::size_t>(tuning->note % 12)].label)) + juce::String(tuning->note / 12 - 1);
            menu.addItem(key.value + 1, juce::String(std::string(key.label)) + ":  " + (tuning->fifth ? "fifth " : "root ") + name + ", " +
                             juce::String(tuning->frequency, 1) + " Hz  (" + (cents > 0 ? "+" : "") + juce::String(cents) + " ct)");
        }
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(tune), [view = juce::Component::SafePointer<DrumPanel>(this)](int choice) {
            if (view && choice > 0) view->host.invoke({{"tune-to-key", {{"key", std::int32_t{choice - 1}}}}});
        });
    }

    void update() {
        const auto next = values_of(state);
        if (next != values) repaint();
        values = next;
        screen.show(values);
        const bool tunable = tuning_for(values, 0).has_value();
        tune.setEnabled(tunable);
        tune.setTooltip(tunable ? "Move the tone to the nearest root or fifth of the key of the song" : "This drum has no clear tone to tune");
        for (const auto& item : placed) {
            const bool acts = std::ranges::all_of(parameters[item.parameter].active_when, [&](const ParameterCondition& condition) {
                const auto value = values[find_parameter(condition.parameter)];
                return std::ranges::any_of(condition.values, [&](std::int32_t allowed) { return value == allowed; });
            });
            item.control->setAlpha(acts ? 1.f : .4f);
        }
    }
};
} // namespace

std::unique_ptr<ui::DevicePanel> make_drum_panel(ui::DevicePanelHost host) { return std::make_unique<DrumPanel>(std::move(host)); }

} // namespace kj::native
