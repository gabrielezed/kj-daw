#include "convolver_panel.hpp"

#include "../parameters.hpp"
#include "components/LampButton.hpp"
#include "panel/level_screens.hpp"

#include <algorithm>
#include <ranges>

namespace kj::native {
namespace {
using namespace convolving;
using ui::ControlLook;

// One file as it plays: its shape over time, with the parts that Start and Length leave out. A file dropped here is loaded.
class Slot final : public juce::Component, public juce::FileDragAndDropTarget {
public:
    Slot(ui::Theme& appearance, ui::AudioPicker& chooser, const juce::String& name) : theme(appearance), picker(chooser) {
        setTitle(name + " waveform");
        setWantsKeyboardFocus(false);
    }
    void show(std::optional<ResolvedAudioAsset> next) {
        if (next && audio && next->samples.data() == audio->samples.data()) return;
        audio = std::move(next);
        peaks.clear();
        repaint();
    }
    void show_part(double from, double length_ms) {
        if (std::exchange(start_ms, from) != from || std::exchange(used_ms, length_ms) != length_ms) repaint();
    }
    void show_missing(bool state) {
        if (std::exchange(missing, state) != state) repaint();
    }

    bool isInterestedInFileDrag(const juce::StringArray& files) override { return picker.isInterestedInFileDrag(files); }
    void fileDragEnter(const juce::StringArray&, int, int) override { hover(true); }
    void fileDragExit(const juce::StringArray&) override { hover(false); }
    void filesDropped(const juce::StringArray& files, int x, int y) override {
        hover(false);
        picker.filesDropped(files, x, y);
    }
    void mouseUp(const juce::MouseEvent& event) override {
        if (!audio && getLocalBounds().contains(event.getPosition())) picker.locate();
    }

    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        well(g, theme, area);
        if (!audio) {
            ui::text(g, missing ? "The file is missing. Click to locate it." : "Drop an IR here, or click to load one",
                     getLocalBounds().reduced(8), missing ? theme.colors.danger : theme.colors.muted, 11.5f, missing, juce::Justification::centred);
        } else {
            draw(g, area.reduced(1));
        }
        rim(g, theme, area);
        if (hovered) {
            g.setColour(theme.colors.accent);
            g.drawRoundedRectangle(area.reduced(1), 3.0f, 2.0f);
        }
    }

private:
    ui::Theme& theme;
    ui::AudioPicker& picker;
    std::optional<ResolvedAudioAsset> audio;
    std::vector<float> peaks;
    double start_ms{}, used_ms{longest_seconds * 1000};
    bool missing{}, hovered{};

    void hover(bool state) {
        hovered = state;
        repaint();
    }
    void draw(juce::Graphics& g, juce::Rectangle<float> area) {
        const auto columns = static_cast<std::size_t>(area.getWidth());
        const auto frames = audio->samples.size() / audio->channels;
        if (peaks.size() != columns) {
            peaks.assign(columns, 0);
            float top = 0;
            for (std::size_t i = 0; i < audio->samples.size(); ++i) {
                auto& peak = peaks[std::min(columns - 1, i / audio->channels * columns / frames)];
                peak = std::max(peak, std::abs(audio->samples[i]));
                top = std::max(top, peak);
            }
            // The square root shows the quiet end of a room beside its loud start.
            for (auto& peak : peaks) peak = top > 0 ? std::sqrt(peak / top) : 0;
        }
        const auto duration = static_cast<double>(frames) / audio->rate * 1000;
        const auto place = [&](double ms) { return area.getX() + area.getWidth() * static_cast<float>(std::clamp(ms / duration, 0., 1.)); };
        const auto first = place(start_ms), last = place(start_ms + used_ms);
        for (std::size_t i = 0; i < columns; ++i) {
            const auto x = area.getX() + static_cast<float>(i);
            const auto half = std::max(0.5f, peaks[i] * (area.getHeight() / 2 - 3));
            g.setColour(x >= first - 0.5f && x <= last ? theme.colors.accent : theme.colors.muted.withAlpha(0.35f));
            g.fillRect(x, area.getCentreY() - half, 1.0f, 2 * half);
        }
        g.setColour(theme.colors.ink.withAlpha(0.7f));
        if (first > area.getX() + 1) g.fillRect(first, area.getY(), 1.0f, area.getHeight());
        if (last < area.getRight() - 1) g.fillRect(last, area.getY(), 1.0f, area.getHeight());
        const auto length_text = duration >= 1000 ? juce::String(duration / 1000, 2) + " s" : juce::String(duration, duration < 10 ? 1 : 0) + " ms";
        ui::text(g, length_text + (audio->channels == 1 ? "  mono" : "  stereo"), getLocalBounds().reduced(6, 3).removeFromBottom(12),
                 theme.colors.ink.withAlpha(0.75f), 9.5f, false, juce::Justification::centredRight);
    }
};

// The level over frequency of A, of B and of both together, averaged over a third of an octave.
class ResponseScreen final : public juce::Component, private juce::Timer {
public:
    explicit ResponseScreen(ui::Theme& appearance) : theme(appearance), transform(size) {
        setTitle("Frequency response");
        setInterceptsMouseClicks(false, false);
    }
    void show(std::vector<ResolvedAudioAsset> next) {
        audio = std::move(next);
        if (curves[2].empty()) timerCallback(); // A panel opens with its curve.
        else startTimer(wait_ms);
    }
    void show(const Values& next) {
        const bool other = std::ranges::any_of(std::views::iota(std::size_t{}, next.size()), [&](std::size_t id) { return shapes_response(id) && next[id] != values[id]; });
        const bool blended = next[blend] != values[blend];
        values = next;
        if (other) startTimer(wait_ms); // While a knob moves, the last curve stays until the next is ready.
        else if (blended && !isTimerRunning()) { mix_curves(); repaint(); }
    }
    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        well(g, theme, area);
        const auto view = area.reduced(1);
        for (const auto& [frequency, name] : {std::pair{50., "50"}, {100., "100"}, {200., "200"}, {500., "500"}, {1'000., "1k"}, {2'000., "2k"}, {5'000., "5k"}, {10'000., "10k"}}) {
            const auto x = view.getX() + view.getWidth() * position(frequency);
            g.setColour(theme.colors.grid);
            g.drawVerticalLine(juce::roundToInt(x), view.getY(), view.getBottom());
            ui::text(g, name, {juce::roundToInt(x) + 3, getHeight() - 14, 30, 12}, theme.colors.muted, 9);
        }
        for (int down = 12; down < range; down += 12) {
            const auto y = view.getY() + view.getHeight() * static_cast<float>(down) / range;
            g.setColour(theme.colors.grid);
            g.drawHorizontalLine(juce::roundToInt(y), view.getX(), view.getRight());
            ui::text(g, juce::String(static_cast<int>(top) - down), {5, juce::roundToInt(y) + 1, 30, 11}, theme.colors.muted, 9);
        }
        const std::array colours{theme.colors.focus, theme.colors.muted, theme.colors.accent};
        g.saveState();
        g.reduceClipRegion(getLocalBounds().reduced(1));
        for (std::size_t c = 0; c < curves.size(); ++c) {
            if (curves[c].empty() || (c < 2 && (curves[0].empty() || curves[1].empty()))) continue; // One file needs one line.
            juce::Path line;
            for (std::size_t i = 0; i < curves[c].size(); ++i) {
                const juce::Point<float> at{view.getX() + view.getWidth() * static_cast<float>(i) / static_cast<float>(points - 1),
                                            view.getY() + view.getHeight() * (static_cast<float>(top) - curves[c][i]) / range};
                if (i) line.lineTo(at); else line.startNewSubPath(at);
            }
            g.setColour(colours[c].withAlpha(c == 2 ? 1.0f : 0.75f));
            g.strokePath(line, juce::PathStrokeType(c == 2 ? 2.0f : 1.2f));
        }
        g.restoreState();
        if (!curves[0].empty() && !curves[1].empty()) {
            int x = getWidth() - 128;
            for (std::size_t c = 0; c < 3; ++c) {
                g.setColour(colours[c]);
                g.fillEllipse(static_cast<float>(x), 7, 6, 6);
                ui::text(g, std::array{"A", "B", "Blend"}[c], {x + 9, 3, 40, 14}, theme.colors.ink, 10);
                x += 34;
            }
        }
        if (curves[2].empty()) ui::text(g, "No IR: the sound passes unchanged", getLocalBounds(), theme.colors.muted, 11.5f, false, juce::Justification::centred);
        rim(g, theme, area);
    }

private:
    static constexpr std::size_t size = std::size_t{1} << 17, points = 240;
    static constexpr int wait_ms = 40;
    static constexpr float range = 48;
    using Spectrum = std::array<std::vector<std::complex<float>>, 2>; // Left and right.

    static float position(double frequency) { return static_cast<float>(std::log(frequency / 20) / std::log(1'000.)); }

    void timerCallback() override {
        stopTimer();
        rate = 44'100;
        for (const auto& item : audio) rate = std::max(rate, static_cast<double>(item.rate));
        rate = std::min(rate, 96'000.);
        auto shape = values;
        // The first second or more decides the curve, and longer transforms would make the knobs stutter.
        shape[length] = std::min(shape[length], .95 * static_cast<double>(size) / rate * 1000);
        auto pair = prepare_pair(audio, rate, shape);
        std::vector<float> re(size), im(size);
        for (std::size_t slot = 0; slot < 2; ++slot) {
            for (auto& side : spectra[slot]) side.clear();
            if (!pair.has(slot)) continue;
            const auto& taps = pair.slots[slot].taps;
            std::ranges::fill(re, 0.f);
            std::ranges::fill(im, 0.f);
            std::copy_n(taps.side(0).begin(), std::min(size, taps.side(0).size()), re.begin());
            std::copy_n(taps.side(1).begin(), std::min(size, taps.side(1).size()), im.begin());
            transform.forward(re, im);
            for (auto& side : spectra[slot]) side.resize(size / 2);
            for (std::size_t k = 1; k < size / 2; ++k) { // Two real sounds share one complex transform.
                const std::complex<float> here{re[k], im[k]}, mirror{re[size - k], -im[size - k]};
                spectra[slot][0][k] = .5f * (here + mirror);
                spectra[slot][1][k] = std::complex<float>(0, -.5f) * (here - mirror);
            }
        }
        both = pair.has(0) && pair.has(1);
        mix_curves();
        repaint();
    }
    std::vector<float> curve(float a, float b) const {
        std::vector<double> sums(size / 2 + 1);
        for (std::size_t k = 0; k < size / 2; ++k) {
            double power = 0;
            for (std::size_t c = 0; c < 2; ++c) {
                std::complex<float> value{};
                if (!spectra[0][c].empty()) value += a * spectra[0][c][k];
                if (!spectra[1][c].empty()) value += b * spectra[1][c][k];
                power += static_cast<double>(std::norm(value)) / 2;
            }
            sums[k + 1] = sums[k] + power;
        }
        std::vector<float> result(points);
        for (std::size_t i = 0; i < points; ++i) {
            const auto centre = 20 * std::pow(1'000., static_cast<double>(i) / (points - 1)) / rate * static_cast<double>(size);
            const auto first = std::clamp<std::size_t>(static_cast<std::size_t>(centre * std::exp2(-1. / 6)), 1, size / 2 - 1);
            const auto last = std::clamp<std::size_t>(static_cast<std::size_t>(centre * std::exp2(1. / 6)) + 1, first + 1, size / 2);
            result[i] = static_cast<float>(10 * std::log10(std::max(1e-20, (sums[last] - sums[first]) / static_cast<double>(last - first))));
        }
        return result;
    }
    void mix_curves() {
        const bool a = !spectra[0][0].empty(), b = !spectra[1][0].empty();
        const auto share = static_cast<float>(!a ? 1 : !b ? 0 : values[blend] / 100);
        curves[0] = both ? curve(1, 0) : std::vector<float>{};
        curves[1] = both ? curve(0, 1) : std::vector<float>{};
        curves[2] = a || b ? curve(1 - share, share) : std::vector<float>{};
        float highest = -200;
        for (const auto& line : curves) for (const auto level : line) highest = std::max(highest, level);
        top = curves[2].empty() ? 24 : 6 * std::ceil((highest + 3) / 6);
    }

    ui::Theme& theme;
    dsp::Fourier<float> transform;
    std::vector<ResolvedAudioAsset> audio;
    Values values{values_of({})};
    std::array<Spectrum, 2> spectra;
    std::array<std::vector<float>, 3> curves;
    double rate{48'000};
    float top{24};
    bool both{};
};

class Meters final : public juce::Component {
public:
    explicit Meters(ui::Theme& appearance) : theme(appearance) { setInterceptsMouseClicks(false, false); }
    void add(std::span<const ReadingFeed::Values> entries) {
        for (const auto& values : entries) {
            for (std::size_t i = 0; i < 2; ++i) shown[i] = std::max(values[i], shown[i] - 0.4f); // 40 dB per second
            recent[end] = {values[0], values[1]};
            end = (end + 1) % recent.size();
        }
        repaint();
    }
    void paint(juce::Graphics& g) override {
        constexpr int head = 16, foot = 16;
        const auto column = getWidth() / 2;
        for (std::size_t i = 0; i < 2; ++i) {
            const auto x = static_cast<int>(i) * column;
            float held = -100;
            for (const auto& entry : recent) held = std::max(held, entry[i]);
            ui::text(g, i ? "OUT" : "IN", {x, 0, column, 14}, theme.colors.muted, 10.5f, true, juce::Justification::centred);
            const juce::Rectangle<float> area(static_cast<float>(x + column / 2 - 7), head, 14, static_cast<float>(getHeight() - head - foot));
            well(g, theme, area);
            g.setColour(shown[i] > -0.05f ? theme.colors.danger : theme.colors.meter);
            g.fillRect(area.withTop(area.getBottom() - area.getHeight() * juce::jlimit(0.0f, 1.0f, (shown[i] + 48) / 54)));
            rim(g, theme, area);
            ui::text(g, held <= -99 ? "-inf" : juce::String(held, 1), {x, getHeight() - 13, column, 13}, held > 0 ? theme.colors.danger : theme.colors.ink,
                     10, false, juce::Justification::centred);
        }
    }

private:
    ui::Theme& theme;
    std::array<float, 2> shown{-100, -100};
    std::array<std::array<float, 2>, 100> recent = [] {
        std::array<std::array<float, 2>, 100> silent;
        silent.fill({-100, -100});
        return silent;
    }();
    std::size_t end{};
};

class ConvolverPanel final : public ui::DevicePanel {
public:
    explicit ConvolverPanel(ui::DevicePanelHost owner)
        : host(std::move(owner)), theme(host.theme), frames(theme), pickers{&host.audio(bindings[0].id), &host.audio(bindings[1].id)},
          slots{{{theme, *pickers[0], "IR A"}, {theme, *pickers[1], "IR B"}}}, screen(theme), meters(theme) {
        setTitle("IR Loader panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);
        for (std::size_t i = 0; i < 2; ++i) {
            const auto x = static_cast<int>(i) * (half + gap);
            frame(x, 0, half, first, i ? "IR B" : "IR A");
            addAndMakeVisible(*pickers[i]);
            pickers[i]->setBounds(x + 10, 34, half - 20, ui::AudioPicker::height);
            addAndMakeVisible(slots[i]);
            slots[i].setBounds(x + 10, 64, half - 20, first - 74);
        }
        place("invert-b", {width - 40, 0, 32, 26});
        captions.push_back({"Invert", {width - 86, 6, 44, 14}});

        const auto second = first + gap, third = second + middle + gap;
        frame(0, second, left, middle, "Response");
        addAndMakeVisible(screen);
        screen.setBounds(10, second + 34, left - 20, middle - 44);
        frame(0, third, left, row, "Shape");
        int x = 12;
        for (const auto id : {blend, delay_b, start, length, mix}) {
            if (id == mix) x += 14;
            place(parameters[id].id, {x + 3, third + 31, cell - 6, 70});
            captions.push_back({juce::String(std::string(parameters[id].label)), {x, third + 103, cell, 14}});
            x += cell;
        }
        const auto side = left + gap;
        frame(side, second, width - side, middle + gap + row, "Output");
        place("auto-level", {width - 40, second + 32, 32, 26});
        captions.push_back({"Auto Level", {side + 8, second + 38, 72, 14}});
        const auto deep = middle + gap + row;
        place("level", {side + 8, second + 62, 72, deep - 84}, ControlLook::fader);
        captions.push_back({"Level", {side + 8, second + deep - 19, 72, 14}});
        addAndMakeVisible(meters);
        meters.setBounds(side + 84, second + 64, width - side - 92, deep - 74);
        setSize(width, third + row);
        frames.setBounds(getLocalBounds());
    }

    void show(const DeviceState& state) override {
        values = values_of(state);
        for (std::size_t i = 0; i < 2; ++i) slots[i].show_missing(pickers[i]->missing());
        update();
    }
    void show_audio(std::vector<ResolvedAudioAsset> audio) override {
        for (std::size_t i = 0; i < 2; ++i) {
            const auto found = std::ranges::find(audio, bindings[i].id, &ResolvedAudioAsset::binding);
            slots[i].show(found == audio.end() ? std::nullopt : std::optional(*found));
            slots[i].show_missing(pickers[i]->missing());
        }
        screen.show(std::move(audio));
    }
    void hear(std::string_view parameter, const ParameterValue& value) override {
        const auto found = std::ranges::find(parameters, parameter, &ParameterDescriptor::id);
        if (found == parameters.end()) return;
        values[static_cast<std::size_t>(found - parameters.begin())] = number(value);
        update();
    }
    void measured(std::span<const ReadingFeed::Values> entries) override { meters.add(entries); }
    void paintOverChildren(juce::Graphics& g) override {
        for (const auto& caption : captions) ui::text(g, caption.name, caption.area, theme.colors.muted, 10.5f, false, juce::Justification::centred);
    }

private:
    static constexpr int width = 720, gap = 8, half = (width - gap) / 2, left = 556, first = 168, middle = 168, row = 122, cell = 103;
    struct Caption { juce::String name; juce::Rectangle<int> area; };

    ui::DevicePanelHost host;
    ui::Theme& theme;
    ui::ControlPanels frames;
    std::array<ui::AudioPicker*, 2> pickers;
    std::array<Slot, 2> slots;
    ResponseScreen screen;
    Meters meters;
    Values values{};
    std::vector<Caption> captions;

    void frame(int x, int y, int w, int h, const juce::String& name) { frames.panels.push_back({{x, y, w, h}, name}); }
    void place(std::string_view id, juce::Rectangle<int> area, ControlLook look = ControlLook::standard) {
        auto& made = host.control(id, look);
        addAndMakeVisible(made);
        made.setBounds(area);
    }
    void update() {
        for (auto& slot : slots) slot.show_part(values[start], values[length]);
        screen.show(values);
    }
};
} // namespace

std::unique_ptr<ui::DevicePanel> make_convolver_panel(ui::DevicePanelHost host) { return std::make_unique<ConvolverPanel>(std::move(host)); }

} // namespace kj::native
