#include "equalizer_panel.hpp"

#include "../settings.hpp"
#include "components/LampButton.hpp"
#include "panel/analyzer.hpp"
#include "panel/level_screens.hpp"

#include <map>
#include <set>

namespace kj::native {
namespace {
using namespace eq;
using ui::ControlLook;
using Changes = ui::DevicePanelHost::Changes;

constexpr std::array shape_names{"Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut", "Notch", "Tilt"};
constexpr std::array placement_names{"Stereo", "Left", "Right", "Mid", "Side"};
constexpr double lowest = 10, highest = 30'000;

juce::Colour band_colour(std::size_t band) { return ui::track_colour(band + 1); }
juce::String frequency_name(double frequency) {
    return frequency >= 1'000 ? juce::String(frequency / 1'000, frequency < 10'000 ? 2 : 1) + "k" : juce::String(juce::roundToInt(frequency));
}

// What the screen and the rows share: the settings as they sound, the chosen bands and how to change them.
struct Desk {
    ui::DevicePanelHost host;
    std::vector<double> saved, values;     // Committed, and with a gesture that is still going on.
    std::array<float, band_count> moved{}; // How far each range moves its band now, in positive decibels.
    std::set<std::size_t> chosen;
    std::size_t current{};
    std::function<void()> updated;         // After any change of the above.

    explicit Desk(ui::DevicePanelHost owner) : host(std::move(owner)) {
        saved = values = values_of({}, host.provider.parameters);
    }
    BandSettings band(std::size_t at) const { return band_settings(values, at); }
    double value(std::size_t at, Field field) const { return values[index(at, field)]; }
    bool used(std::size_t at) const {
        for (std::size_t i = at * field_count; i < (at + 1) * field_count; ++i)
            if (values[i] != plain(host.provider.parameters[i].initial)) return true;
        return false;
    }
    // Into the range and to the step of a parameter.
    double fit(std::size_t at, double value) const {
        const auto& parameter = host.provider.parameters[at];
        return juce::jlimit(parameter.minimum, parameter.maximum, std::round(value / parameter.step) * parameter.step);
    }
    Changes named(const std::map<std::size_t, double>& wanted) const {
        Changes list;
        for (const auto& [at, value] : wanted) {
            const auto& parameter = host.provider.parameters[at];
            list.emplace_back(std::string(parameter.id), parameter.kind == ParameterKind::continuous ? ParameterValue{value}
                              : parameter.kind == ParameterKind::boolean ? ParameterValue{value != 0} : ParameterValue{static_cast<std::int32_t>(value)});
        }
        return list;
    }
    // Plays and shows values that are not committed.
    void preview(const std::map<std::size_t, double>& wanted) {
        values = saved;
        for (const auto& [at, value] : wanted) values[at] = value;
        host.preview(named(wanted));
        updated();
    }
    void cancel() {
        values = saved;
        host.preview({});
        updated();
    }
    void write(const std::map<std::size_t, double>& wanted) { host.write(named(wanted)); }
    void choose(std::size_t at, bool add = false) {
        if (!add) chosen.clear();
        chosen.insert(at);
        current = at;
        updated();
    }
    void toggle_choice(std::size_t at) {
        if (chosen.contains(at) && chosen.size() > 1) {
            chosen.erase(at);
            current = *chosen.begin();
            updated();
        } else choose(at, true);
    }
    void remove(const std::set<std::size_t>& bands) {
        std::vector<DeviceInvocation> calls;
        for (const auto at : bands) if (used(at)) calls.push_back({"remove-band", {{"band", static_cast<std::int32_t>(at + 1)}}});
        if (!calls.empty()) host.invoke(std::move(calls));
    }
    std::map<std::size_t, double> new_band(std::size_t at, Shape kind, double frequency, double gain) const {
        return {{index(at, on), 1}, {index(at, shape), static_cast<double>(kind)}, {index(at, eq::frequency), fit(index(at, eq::frequency), frequency)},
                {index(at, eq::gain), has_gain(kind) ? fit(index(at, eq::gain), gain) : 0}};
    }
    // Lets the device refuse with its own message.
    void refuse_band() { host.invoke({{"add-band", {}}}); }
};

// The spectrum, the curve and a point for each band.
class Screen final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr int strip = 24; // Frequencies and piano keys.
    std::array<Trace, 4> traces; // Input, output, key and the compared channel.
    bool frozen{};
    double reach{12}; // Decibels from the middle to the top.
    bool solo_held{};
    std::function<void(std::size_t)> menu;

    explicit Screen(Desk& owner) : desk(owner), theme(owner.host.theme) {
        setTitle("Equalizer curve");
        setTooltip("Double-click to add a band. Drag its point to move it, use the wheel for Q and Alt-drag for its range. Left/Right moves frequency by one semitone; Up/Down moves gain by 0.5 dB. Delete/Backspace removes selected bands. Escape cancels a gesture.");
        setWantsKeyboardFocus(true);
    }
    ~Screen() override { if (!gesture.empty()) desk.host.preview({}); }

    void advance(float seconds) {
        if (wheel_rest > 0 && (wheel_rest -= seconds) <= 0) finish();
        if (!frozen) for (auto& trace : traces) trace.advance(edges, seconds);
        repaint();
    }
    void resized() override {
        edges.resize(static_cast<std::size_t>(getWidth()) + 1);
        for (std::size_t i = 0; i < edges.size(); ++i) edges[i] = frequency_at(static_cast<float>(i));
    }
    // Ends a movement of the wheel, which has no end of its own.
    void finish() {
        wheel_rest = 0;
        if (dragging == Drag::none && !gesture.empty()) desk.write(std::exchange(gesture, {}));
    }

    float x_of(double frequency) const { return static_cast<float>(std::log(frequency / lowest) / std::log(highest / lowest) * getWidth()); }
    double frequency_at(float x) const { return lowest * std::pow(highest / lowest, static_cast<double>(x) / getWidth()); }
    float y_of(double decibels) const { return half() - static_cast<float>(decibels / reach) * (half() - 10); }
    double gain_at(float y) const { return static_cast<double>(half() - y) / (half() - 10) * reach; }
    juce::Point<float> point_of(std::size_t band) const {
        const auto now = desk.band(band);
        const auto y = has_gain(now.band.shape) ? y_of(desk.value(band, eq::gain)) : half();
        return {x_of(desk.value(band, eq::frequency)), juce::jlimit(8.f, plot() - 8.f, y)};
    }

    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        well(g, theme, area);
        {
            juce::Graphics::ScopedSaveState clip(g);
            g.reduceClipRegion(getLocalBounds().withHeight(static_cast<int>(plot())));
            grid(g);
            spectra(g);
            curves(g);
            points(g);
            if (!rubber.isEmpty()) {
                g.setColour(theme.colors.focus.withAlpha(.15f));
                g.fillRect(rubber);
                g.setColour(theme.colors.focus);
                g.drawRect(rubber, 1);
            }
            legend(g);
        }
        keys(g);
        rim(g, theme, area);
        if (hasKeyboardFocus(false)) {
            g.setColour(theme.colors.focus.withAlpha(.6f));
            g.drawRoundedRectangle(area.reduced(1), 3, 1);
        }
    }

    void mouseMove(const juce::MouseEvent& event) override {
        pointer = event.position;
        setMouseCursor(band_near(event.position) ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
    }
    void mouseExit(const juce::MouseEvent&) override { pointer.reset(); }

    void mouseDown(const juce::MouseEvent& event) override {
        finish();
        const auto found = band_near(event.position);
        if (event.mods.isPopupMenu()) {
            if (found) {
                if (!desk.chosen.contains(*found)) desk.choose(*found);
                if (menu) menu(*found);
            }
            return;
        }
        if (found) {
            if (event.mods.isCtrlDown() || event.mods.isCommandDown() || event.mods.isShiftDown()) desk.toggle_choice(*found);
            else if (!desk.chosen.contains(*found)) desk.choose(*found);
            else { desk.current = *found; desk.updated(); }
            held = *found;
            dragging = event.mods.isAltDown() ? Drag::range : Drag::points;
        } else if (const auto peak = frozen ? peak_near(event.position) : std::nullopt) {
            const auto free = free_band(desk.saved, desk.host.provider.parameters);
            if (!free) { desk.refuse_band(); return; }
            held = *free;
            peak_place = *peak;
            dragging = Drag::peak;
        } else dragging = Drag::rubber;
    }
    void mouseDrag(const juce::MouseEvent& event) override {
        pointer = event.position;
        if (dragging == Drag::none) return;
        const auto fine = event.mods.isShiftDown() ? .2f : 1.f; // Shift before the button chooses, and during a drag it slows.
        const auto offset = event.getOffsetFromDragStart().toFloat() * fine;
        if (dragging == Drag::rubber) {
            rubber = juce::Rectangle<int>(event.getMouseDownPosition(), event.getPosition());
            return;
        }
        if (gesture.empty() && !event.mouseWasDraggedSinceMouseDown()) return;
        const auto ratio = std::pow(highest / lowest, static_cast<double>(offset.x) / getWidth());
        const auto raise = -static_cast<double>(offset.y) / (half() - 10) * reach;
        if (dragging == Drag::peak) gesture = desk.new_band(held, Shape::bell, peak_place, raise);
        else {
            gesture.clear();
            for (const auto band : desk.chosen) {
                const auto place = index(band, eq::frequency), level = index(band, eq::gain), range = index(band, eq::range);
                const auto kind = static_cast<Shape>(static_cast<int>(desk.saved[index(band, eq::shape)]));
                if (dragging == Drag::range) {
                    if (has_range(kind)) gesture[range] = desk.fit(range, desk.saved[range] + raise);
                    continue;
                }
                gesture[place] = desk.fit(place, desk.saved[place] * ratio);
                if (has_gain(kind)) gesture[level] = desk.fit(level, desk.saved[level] + raise);
            }
        }
        desk.preview(gesture);
        if (dragging == Drag::peak && desk.current != held) desk.choose(held);
    }
    void mouseUp(const juce::MouseEvent&) override {
        const auto ended = std::exchange(dragging, Drag::none);
        if (ended == Drag::rubber) {
            std::set<std::size_t> inside;
            for (std::size_t band = 0; band < band_count; ++band) if (desk.used(band) && rubber.toFloat().contains(point_of(band))) inside.insert(band);
            rubber = {};
            if (!inside.empty()) {
                desk.chosen = inside;
                desk.current = *inside.begin();
                desk.updated();
            }
        } else if (!gesture.empty()) desk.write(std::exchange(gesture, {}));
    }
    void mouseDoubleClick(const juce::MouseEvent& event) override {
        if (const auto found = band_near(event.position)) {
            desk.write({{index(*found, on), desk.value(*found, on) != 0 ? 0. : 1.}});
            return;
        }
        add_at(frequency_at(event.position.x), gain_at(event.position.y));
    }
    // A band that suits its place: cuts and shelves at the ends, a bell between them.
    void add_at(double frequency, double gain) {
        const auto free = free_band(desk.saved, desk.host.provider.parameters);
        if (!free) return desk.refuse_band();
        const auto kind = frequency < 30 ? Shape::low_cut : frequency < 100 ? Shape::low_shelf : frequency > 18'000 ? Shape::high_cut
                        : frequency > 9'000 ? Shape::high_shelf : Shape::bell;
        desk.write(desk.new_band(*free, kind, frequency, gain));
        desk.choose(*free);
    }
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override {
        if (dragging != Drag::none) return;
        const auto found = band_near(event.position);
        if (found && !desk.chosen.contains(*found)) { finish(); desk.choose(*found); }
        if (desk.chosen.empty()) return;
        const auto turn = (wheel.isReversed ? -1 : 1) * (wheel.deltaY != 0 ? wheel.deltaY : wheel.deltaX);
        for (const auto band : desk.chosen) {
            if (!desk.used(band)) continue;
            const auto at = index(band, eq::q);
            const auto before = gesture.contains(at) ? gesture[at] : desk.saved[at];
            gesture[at] = desk.fit(at, before * std::pow(2., static_cast<double>(turn) * 1.2));
        }
        if (gesture.empty()) return;
        desk.preview(gesture);
        wheel_rest = .4f;
    }
    bool keyPressed(const juce::KeyPress& key) override {
        if (key == juce::KeyPress::escapeKey && !gesture.empty()) {
            gesture.clear();
            dragging = Drag::none;
            wheel_rest = 0;
            desk.cancel();
            return true;
        }
        if (desk.chosen.empty()) return false;
        if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey) { finish(); desk.remove(desk.chosen); return true; }
        const auto side = key == juce::KeyPress::rightKey ? 1 : key == juce::KeyPress::leftKey ? -1 : 0;
        const auto up = key == juce::KeyPress::upKey ? 1 : key == juce::KeyPress::downKey ? -1 : 0;
        if (!side && !up) return false;
        finish();
        std::map<std::size_t, double> wanted;
        for (const auto band : desk.chosen) {
            if (!desk.used(band)) continue;
            const auto place = index(band, eq::frequency), level = index(band, eq::gain);
            if (side) wanted[place] = desk.fit(place, desk.saved[place] * std::pow(2., side / 12.));
            else if (has_gain(desk.band(band).band.shape)) wanted[level] = desk.fit(level, desk.saved[level] + .5 * up);
        }
        if (!wanted.empty()) desk.write(wanted);
        return true;
    }
    void focusGained(FocusChangeType) override { repaint(); }
    void focusLost(FocusChangeType) override { repaint(); }

private:
    enum class Drag { none, points, range, peak, rubber };
    Desk& desk;
    ui::Theme& theme;
    std::vector<double> edges{lowest, highest};
    std::optional<juce::Point<float>> pointer;
    std::map<std::size_t, double> gesture; // Values by parameter that are heard but not committed.
    Drag dragging{};
    std::size_t held{};
    double peak_place{};
    juce::Rectangle<int> rubber;
    float wheel_rest{};

    float plot() const { return static_cast<float>(getHeight() - strip); }
    float half() const { return plot() / 2; }
    // The spectrum has its own scale, tilted so that common music looks level.
    static constexpr float top_level = -6, span = 84, tilt_per_octave = 4.5f;
    float level_y(float level, double frequency) const {
        const auto shown = level + tilt_per_octave * static_cast<float>(std::log2(frequency / 1'000));
        return juce::jlimit(-2.f, plot() + 2, (top_level - shown) / span * plot());
    }

    std::optional<std::size_t> band_near(juce::Point<float> at) const {
        std::optional<std::size_t> found;
        auto nearest = 13.f;
        for (std::size_t band = 0; band < band_count; ++band) {
            if (!desk.used(band)) continue;
            // Of two points in one place, the chosen band is on top.
            const auto distance = point_of(band).getDistanceFrom(at) - (band == desk.current ? .5f : 0.f);
            if (distance < nearest) { nearest = distance; found = band; }
        }
        return found;
    }
    // The top of the nearest peak of the frozen spectrum.
    std::optional<double> peak_near(juce::Point<float> at) const {
        const auto& levels = traces[1].levels;
        const auto shown = [&](int x) { return level_y(levels[static_cast<std::size_t>(x)], edges[static_cast<std::size_t>(x)]); };
        int best = -1;
        for (int x = std::max(1, static_cast<int>(at.x) - 14); x < std::min(static_cast<int>(levels.size()) - 1, static_cast<int>(at.x) + 15); ++x)
            if (best < 0 || shown(x) < shown(best)) best = x;
        if (best < 0 || std::abs(shown(best) - at.y) > 24) return {};
        return std::sqrt(edges[static_cast<std::size_t>(best)] * edges[static_cast<std::size_t>(best) + 1]);
    }

    void grid(juce::Graphics& g) const {
        const auto step = reach <= 3 ? 1. : reach <= 6 ? 2. : reach <= 12 ? 3. : 10.;
        for (auto level = -std::floor(reach / step) * step; level <= reach + .01; level += step) {
            g.setColour(std::abs(level) < .01 ? theme.colors.line : theme.colors.grid);
            g.drawHorizontalLine(juce::roundToInt(y_of(level)), 0, static_cast<float>(getWidth()));
            ui::text(g, (level > 0 ? "+" : "") + juce::String(juce::roundToInt(level)), {getWidth() - 34, juce::roundToInt(y_of(level)) + (y_of(level) < 13 ? 1 : -13), 28, 12},
                     theme.colors.muted, 9, false, juce::Justification::centredRight);
        }
        for (double decade = 10; decade < highest; decade *= 10)
            for (int times = 1; times < 10; ++times) {
                const auto f = decade * times;
                if (f <= lowest || f >= highest) continue;
                g.setColour(times == 1 ? theme.colors.line.withAlpha(.7f) : theme.colors.grid);
                g.drawVerticalLine(juce::roundToInt(x_of(f)), 0, plot());
            }
    }
    void spectra(juce::Graphics& g) const {
        const auto path_of = [&](const Trace& trace, bool closed) {
            juce::Path path;
            for (std::size_t i = 0; i < trace.levels.size(); ++i) {
                const auto y = level_y(trace.levels[i], edges[i]);
                if (i) path.lineTo(static_cast<float>(i), y);
                else path.startNewSubPath(0, y);
            }
            if (closed) {
                path.lineTo(static_cast<float>(getWidth()), plot() + 2);
                path.lineTo(0, plot() + 2);
                path.closeSubPath();
            }
            return path;
        };
        if (traces[0].visible()) {
            g.setColour(theme.colors.muted.withAlpha(.22f));
            g.fillPath(path_of(traces[0], true));
        }
        for (const auto& [at, colour, width] : {std::tuple{3, theme.colors.danger.withAlpha(.75f), 1.f}, {2, theme.colors.focus.withAlpha(.7f), 1.f},
                                                {1, theme.colors.meter.withAlpha(.85f), 1.2f}}) {
            const auto& trace = traces[static_cast<std::size_t>(at)];
            if (!trace.visible()) continue;
            g.setColour(colour);
            g.strokePath(path_of(trace, false), juce::PathStrokeType(width));
        }
    }
    void curves(juce::Graphics& g) const {
        const auto rate = static_cast<double>(traces[1].rate());
        const auto columns = static_cast<std::size_t>(getWidth());
        std::vector<double> squares(columns);
        for (std::size_t i = 0; i < columns; ++i) squares[i] = place(edges[i], rate);
        using Line = std::vector<float>;
        const auto line_of = [&](const Band& band) {
            const auto sections = design(band, rate);
            Line line(columns);
            for (std::size_t i = 0; i < columns; ++i) line[i] = static_cast<float>(20 * std::log10(std::max(1e-9, sections.magnitude(squares[i]))));
            return line;
        };
        const auto path_of = [&](const Line& line) {
            juce::Path path;
            for (std::size_t i = 0; i < columns; ++i) {
                const auto y = juce::jlimit(-4.f, plot() + 4, y_of(line[i]));
                if (i) path.lineTo(static_cast<float>(i), y);
                else path.startNewSubPath(0, y);
            }
            return path;
        };
        std::array<Line, 5> sums; // Stereo, and what the bands of each other part add to it.
        for (std::size_t at = 0; at < band_count; ++at) {
            const auto now = desk.band(at);
            const bool chosen = desk.chosen.contains(at);
            if (!now.on) continue;
            const auto line = line_of(now.band);
            if (now.range != 0) {
                // The space that the range can use, and the place where the band is now.
                auto far = now.band;
                far.gain += now.range;
                auto space = path_of(line);
                const auto end = line_of(far);
                for (std::size_t i = columns; i-- > 0;) space.lineTo(static_cast<float>(i), juce::jlimit(-4.f, plot() + 4, y_of(end[i])));
                space.closeSubPath();
                g.setColour(band_colour(at).withAlpha(chosen ? .28f : .14f));
                g.fillPath(space);
            }
            auto live = now.band;
            live.gain += std::copysign(static_cast<double>(desk.moved[at]), now.range);
            const auto heard = desk.moved[at] > 0 && now.range != 0 ? line_of(live) : line;
            if (chosen) {
                auto body = path_of(heard);
                body.lineTo(static_cast<float>(getWidth()), y_of(0));
                body.lineTo(0, y_of(0));
                body.closeSubPath();
                g.setColour(band_colour(at).withAlpha(.16f));
                g.fillPath(body);
                g.setColour(band_colour(at).withAlpha(.8f));
                g.strokePath(path_of(heard), juce::PathStrokeType(1));
            }
            auto& sum = sums[static_cast<std::size_t>(now.placement)];
            if (sum.empty()) sum.assign(columns, 0);
            for (std::size_t i = 0; i < columns; ++i) sum[i] += heard[i];
        }
        const auto output = static_cast<float>(desk.values[eq::output]);
        if (sums[0].empty()) sums[0].assign(columns, 0);
        for (auto& level : sums[0]) level += output;
        g.setColour(theme.colors.ink);
        g.strokePath(path_of(sums[0]), juce::PathStrokeType(2));
        for (std::size_t part = 1; part < sums.size(); ++part) {
            if (sums[part].empty()) continue;
            for (std::size_t i = 0; i < columns; ++i) sums[part][i] += sums[0][i];
            const auto path = path_of(sums[part]);
            juce::Path dashed;
            constexpr std::array dashes{6.f, 3.f};
            juce::PathStrokeType(1.6f).createDashedStroke(dashed, path, dashes.data(), 2);
            g.fillPath(dashed);
            // Named where it leaves the stereo curve furthest.
            std::size_t far = 0;
            for (std::size_t i = 20; i + 20 < columns; ++i)
                if (std::abs(sums[part][i] - sums[0][i]) > std::abs(sums[part][far] - sums[0][far])) far = i;
            ui::text(g, placement_names[part], {static_cast<int>(far) - 20, juce::roundToInt(juce::jlimit(2.f, plot() - 16, y_of(sums[part][far]) - 16)), 40, 13},
                     theme.colors.ink, 10, true, juce::Justification::centred);
        }
    }
    void points(juce::Graphics& g) const {
        const auto draw = [&](std::size_t band) {
            const auto at = point_of(band);
            const bool active = desk.value(band, on) != 0, chosen = desk.chosen.contains(band);
            const auto colour = band_colour(band);
            if (chosen) {
                g.setColour(colour.withAlpha(.35f));
                g.fillEllipse(juce::Rectangle<float>(28, 28).withCentre(at));
            }
            const auto dot = juce::Rectangle<float>(18, 18).withCentre(at);
            g.setColour(active ? colour : theme.colors.well);
            g.fillEllipse(dot);
            g.setColour(active ? theme.colors.ink : colour);
            g.drawEllipse(dot, chosen ? 2.f : 1.f);
            ui::text(g, juce::String(band + 1), dot.toNearestInt().expanded(3, 0), active ? juce::Colours::white : theme.colors.muted, 10, true,
                     juce::Justification::centred);
        };
        for (std::size_t band = 0; band < band_count; ++band) if (desk.used(band) && band != desk.current) draw(band);
        if (desk.used(desk.current)) draw(desk.current);
    }
    void legend(juce::Graphics& g) const {
        int x = 8;
        const auto entry = [&](const char* name, juce::Colour colour, int width) {
            g.setColour(colour);
            g.fillEllipse(static_cast<float>(x), 9, 6, 6);
            ui::text(g, name, {x + 10, 5, width, 14}, theme.colors.muted, 10);
            x += width + 14;
        };
        entry("Before", theme.colors.muted, 36);
        entry("After", theme.colors.meter, 28);
        if (traces[2].visible()) entry("Key", theme.colors.focus, 22);
        if (traces[3].visible()) entry("Compared", theme.colors.danger, 50);
        if (!pointer || pointer->y > plot()) return;
        const auto f = frequency_at(pointer->x);
        const auto note = 69 + 12 * std::log2(f / 440);
        const auto nearest = juce::roundToInt(note), cents = juce::roundToInt((note - nearest) * 100);
        auto says = (f < 1'000 ? frequency_name(f) + " Hz" : frequency_name(f).dropLastCharacters(1) + " kHz") + "   " + ui::note_name(juce::jmax(0, nearest)) + (cents < 0 ? " " : " +") + juce::String(cents) + " ct   " +
                    juce::String(gain_at(pointer->y), 1) + " dB";
        ui::text(g, says, {getWidth() - 250, 5, 210, 14}, theme.colors.ink, 10, false, juce::Justification::centredRight);
    }
    void keys(juce::Graphics& g) const {
        const auto top = plot();
        const juce::Colour ivory(0xffd9dee1), ebony(0xff23282c);
        for (int note = 16; note < 136; ++note) {
            const auto edge = [&](double at) { return x_of(440 * std::pow(2., (at - 69) / 12)); };
            const auto left = edge(note - .5), right = edge(note + .5);
            if (right < 0 || left > static_cast<float>(getWidth())) continue;
            const auto step = note % 12;
            const bool black = step == 1 || step == 3 || step == 6 || step == 8 || step == 10;
            g.setColour(black ? ebony : ivory);
            g.fillRect(juce::Rectangle<float>(left, top + 12, right - left - .7f, strip - 13));
        }
        for (int octave = 1; octave < 11; ++octave) // On the C of each octave.
            ui::text(g, juce::String(octave), {juce::roundToInt(x_of(440 * std::pow(2., (12 * (octave + 1) - 69) / 12.))) - 8, static_cast<int>(top) + 12, 16, 11},
                     ebony, 8, true, juce::Justification::centred);
        for (const double f : {20., 50., 100., 200., 500., 1'000., 2'000., 5'000., 10'000., 20'000.}) {
            const auto name = f < 1'000 ? juce::String(juce::roundToInt(f)) : juce::String(juce::roundToInt(f / 1'000)) + "k";
            ui::text(g, name, {juce::roundToInt(x_of(f)) - 20, static_cast<int>(top), 40, 12}, theme.colors.muted, 9, false, juce::Justification::centred);
        }
    }
};

// One band in the row that chooses which one the controls below show.
class BandTab final : public juce::Button {
public:
    BandTab(Desk& owner, std::size_t which) : Button("Band " + juce::String(which + 1)), desk(owner), band(which) {
        setTitle(getName());
        setWantsKeyboardFocus(true);
        onClick = [this] { desk.choose(band); };
    }
    void paintButton(juce::Graphics& g, bool hover, bool) override {
        const auto& theme = desk.host.theme;
        const auto area = getLocalBounds().toFloat().reduced(.5f);
        const bool lit = desk.value(band, on) != 0, shown = desk.current == band;
        g.setColour(theme.colors.panel.interpolatedWith(shown ? band_colour(band) : theme.colors.ink, shown ? .35f : hover ? .16f : .06f));
        g.fillRoundedRectangle(area, 3);
        g.setColour(hasKeyboardFocus(false) ? theme.colors.focus : shown ? band_colour(band) : theme.colors.line);
        g.drawRoundedRectangle(area, 3, shown ? 1.5f : 1);
        const auto lamp = juce::Rectangle<float>(6, 6).withCentre({area.getX() + 9, area.getCentreY()});
        g.setColour(lit ? band_colour(band).brighter(.3f) : theme.colors.backdrop);
        g.fillEllipse(lamp);
        const auto used = desk.used(band);
        ui::text(g, used ? frequency_name(desk.value(band, eq::frequency)) : juce::String(band + 1), getLocalBounds().withTrimmedLeft(15).withTrimmedRight(2),
                 used ? theme.colors.ink : theme.colors.muted, 10.5f, shown, juce::Justification::centred);
    }

private:
    Desk& desk;
    std::size_t band;
};

// How far the range of the shown band moves it now.
class MovementMeter final : public juce::Component {
public:
    explicit MovementMeter(Desk& owner) : desk(owner) { setInterceptsMouseClicks(false, false); }
    void paint(juce::Graphics& g) override {
        const auto& theme = desk.host.theme;
        const auto range = desk.band(desk.current).range;
        const auto moved = range != 0 ? desk.moved[desk.current] : 0.f;
        const auto well_area = getLocalBounds().removeFromTop(48).withSizeKeepingCentre(14, 48).toFloat();
        well(g, theme, well_area);
        if (range != 0) {
            const auto length = juce::jlimit(0.f, 1.f, moved / static_cast<float>(std::abs(range))) * well_area.getHeight();
            g.setColour(theme.colors.focus);
            g.fillRect(range < 0 ? well_area.withHeight(length) : well_area.withTop(well_area.getBottom() - length));
        }
        rim(g, theme, well_area);
        ui::text(g, range == 0 ? juce::String("Static") : juce::String(std::copysign(static_cast<double>(moved), range), 1) + " dB",
                 getLocalBounds().removeFromBottom(15), theme.colors.muted, 10.5f, false, juce::Justification::centred);
    }

private:
    Desk& desk;
};

class EqualizerPanel final : public ui::DevicePanel, private juce::Timer {
public:
    explicit EqualizerPanel(ui::DevicePanelHost owner)
        : desk(std::move(owner)), theme(desk.host.theme), frames(theme), screen(desk), movement(desk),
          freeze(theme, "FREEZE", "Holds the spectrum. Drag one of its peaks to put a band there"),
          difference(theme, "DIFFERENCE", "Hear only what the equalizer changes"),
          equal(theme, "EQUAL LOUDNESS", "Plays the result as loud as the input, for a fair comparison"),
          solo(theme, "SOLO", "Hear only the frequency range around this band") {
        setTitle("EQ panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);
        desk.updated = [this] { refresh(); };

        place(phase, {76, 2, 112, 22});
        place(resolution, {192, 2, 96, 22});
        compare.setTitle("Compare with a channel");
        compare.setTooltip("Shows the spectrum of another track or group over this one");
        compare.onChange = [this] {
            const auto at = compare.getSelectedItemIndex();
            screen.traces[3].clear();
            if (desk.host.watch) desk.host.watch(compared = at > 0 ? channels[static_cast<std::size_t>(at - 1)].id : 0);
        };
        compare.setBounds(300, 2, 170, 22);
        freeze.onClick = [this] { freeze.setToggleState(screen.frozen = !screen.frozen, juce::dontSendNotification); };
        freeze.setBounds(478, 2, 76, 22);
        scale.setTitle("Vertical range");
        scale.setTooltip("Gain at the top of the curve");
        for (std::size_t i = 0; i < reaches.size(); ++i) scale.addItem(juce::String(juce::CharPointer_UTF8("\xc2\xb1")) + juce::String(reaches[i]) + " dB", static_cast<int>(i) + 1);
        scale.setSelectedItemIndex(2, juce::dontSendNotification);
        scale.onChange = [this] { screen.reach = reaches[static_cast<std::size_t>(scale.getSelectedItemIndex())]; screen.repaint(); };
        scale.setBounds(562, 2, 84, 22);
        difference.onClick = [this] { listen("difference", !difference.getToggleState()); };
        difference.setTitle("Listen to difference");
        difference.setBounds(width - 244, 2, 98, 22);
        equal.onClick = [this] { listen("equal-loudness", !equal.getToggleState()); };
        equal.setBounds(width - 138, 2, 130, 22);
        screen.setBounds(8, 32, width - 16, 322);
        screen.menu = [this](std::size_t band) { show_menu(band); };
        for (auto* child : std::initializer_list<juce::Component*>{&compare, &freeze, &scale, &difference, &equal, &screen, &solo, &remove, &movement})
            addAndMakeVisible(child);
        for (std::size_t band = 0; band < band_count; ++band) {
            auto& tab = *tabs.emplace_back(std::make_unique<BandTab>(desk, band));
            constexpr int cell_width = (width - 16) / static_cast<int>(band_count);
            tab.setBounds(8 + static_cast<int>(band) * cell_width, 359, cell_width - 3, 22);
            addAndMakeVisible(tab);
        }

        // The controls of all bands lie in the same places. Only the current ones are visible.
        for (std::size_t band = 0; band < band_count; ++band) {
            place(index(band, on), {28, second + 33, 30, 24});
            place(index(band, shape), {92, second + 33, 124, 22});
            place(index(band, slope), {92, second + 61, 124, 22});
            place(index(band, placement), {92, second + 89, 124, 22});
            place(index(band, key), {328, second + 2, 112, 22});
            int x = 224;
            for (const auto field : {frequency, gain, q, range, threshold}) {
                place(index(band, field), {x + 3, second + 30, cell - 6, 70});
                x += cell;
            }
        }
        int x = 224;
        for (const auto* name : {"Frequency", "Gain", "Q", "Range", "Threshold", "Movement"}) {
            captions.push_back({name, {x, second + 102, cell, 14}});
            x += cell;
        }
        movement.setBounds(224 + 5 * cell, second + 32, cell, 68 + 0);
        movement.setSize(cell, 68);
        solo.setTitle("Solo band");
        freeze.setTitle("Freeze spectrum");
        equal.setTitle("Equal loudness");
        solo.onClick = [this] {
            const auto wanted = static_cast<std::int32_t>(desk.current + 1);
            listen("solo", soloed == wanted ? std::int32_t{0} : wanted);
        };
        solo.setBounds(10, second + 61, 72, 22);
        remove.setButtonText("Remove");
        remove.setTitle("Remove band");
        remove.setTooltip("Switches the band off and resets its settings");
        remove.onClick = [this] { desk.remove({desk.current}); };
        remove.setBounds(10, second + 89, 72, 22);
        captions.push_back({"Range hears", {252, second + 2, 72, 22}});
        if (desk.host.key) {
            auto& source = *desk.host.key;
            source.setInterceptsMouseClicks(false, true); // Its empty heading lies over the tabs.
            addAndMakeVisible(source);
            source.setBounds(440, second + 2 - 37, 324, 70);
        }

        place(amount, {width - 184 + 6, second + 30, cell - 6, 70});
        place(output, {width - 184 + 6 + cell, second + 30, cell - 6, 70});
        captions.push_back({"Amount", {width - 184 + 3, second + 102, cell, 14}});
        captions.push_back({"Output", {width - 184 + 3 + cell, second + 102, cell, 14}});
        setSize(width, second + 122);
        frames.setBounds(getLocalBounds());
        show_channels();
        show_listening();
        refresh();
        startTimerHz(30);
    }
    ~EqualizerPanel() override { if (compared && desk.host.watch) desk.host.watch(0); }

    void show(const DeviceState& state) override {
        desk.saved = desk.values = values_of(state, desk.host.provider.parameters);
        if (std::exchange(opened, true) == false) {
            for (std::size_t band = 0; band < band_count; ++band) if (desk.used(band)) { desk.current = band; desk.chosen = {band}; break; }
        }
        show_channels();
        show_listening();
        refresh();
    }
    void hear(std::string_view parameter, const ParameterValue& value) override {
        const auto& list = desk.host.provider.parameters;
        const auto found = std::ranges::find(list, parameter, &ParameterDescriptor::id);
        if (found == list.end()) return;
        desk.values[static_cast<std::size_t>(found - list.begin())] = plain(value);
        refresh();
    }
    void measured(std::span<const ReadingFeed::Values> entries) override {
        desk.moved = {};
        for (const auto& values : entries)
            for (std::size_t band = 0; band < band_count; ++band) desk.moved[band] = std::max(desk.moved[band], values[band]);
        rested = 0;
        movement.repaint();
    }
    void heard(std::size_t signal, std::span<const float> left, std::span<const float> right, unsigned rate) override {
        if (signal < screen.traces.size()) screen.traces[signal].hear(left, right, rate);
    }
    void paintOverChildren(juce::Graphics& g) override {
        for (const auto& caption : captions) ui::text(g, caption.name, caption.area, theme.colors.muted, 10.5f, false, juce::Justification::centred);
    }

private:
    static constexpr int width = 960, second = 394, cell = 90;
    static constexpr std::array reaches{3, 6, 12, 30};
    struct Caption { juce::String name; juce::Rectangle<int> area; };

    Desk desk;
    ui::Theme& theme;
    ui::ControlPanels frames;
    Screen screen;
    MovementMeter movement;
    ui::LampButton freeze, difference, equal, solo;
    juce::TextButton remove;
    juce::ComboBox compare, scale;
    std::vector<std::unique_ptr<BandTab>> tabs;
    std::map<std::size_t, juce::Component*> controls;
    std::vector<Caption> captions;
    std::vector<ui::DevicePanelHost::Channel> channels;
    std::uint64_t compared{};
    std::int32_t soloed{};
    bool opened{};
    int rested{};

    void place(std::size_t at, juce::Rectangle<int> area) {
        auto& made = desk.host.control(desk.host.provider.parameters[at].id, ControlLook::standard);
        addAndMakeVisible(made);
        made.setBounds(area);
        controls[at] = &made;
    }
    void refresh() {
        frames.panels = {{{0, 0, width, second - 8}, "EQ"},
                         {{0, second, width - 192, 122}, "Band " + juce::String(desk.current + 1)}, {{width - 184, second, 184, 122}, "Output"}};
        for (const auto& [at, control] : controls) {
            const auto& parameter = desk.host.provider.parameters[at];
            if (at < phase) control->setVisible(at / field_count == desk.current);
            // A control without effect stays readable but steps back. The switch of the band itself never does.
            const bool acts = std::ranges::all_of(parameter.active_when, [&](const ParameterCondition& condition) {
                const auto found = std::ranges::find(desk.host.provider.parameters, condition.parameter, &ParameterDescriptor::id);
                const auto now = desk.values[static_cast<std::size_t>(found - desk.host.provider.parameters.begin())];
                return std::ranges::find(condition.values, static_cast<std::int32_t>(now)) != condition.values.end();
            });
            control->setAlpha(acts ? 1.f : .4f);
            // Shows what a gesture on the curve does. The editor brings the committed value back.
            if (auto* knob = dynamic_cast<ui::DeviceKnob*>(control); knob && knob->drag == ui::DeviceKnob::Drag::none)
                knob->setValue(desk.values[at], juce::dontSendNotification);
        }
        solo.setToggleState(soloed == static_cast<std::int32_t>(desk.current + 1), juce::dontSendNotification);
        remove.setEnabled(desk.used(desk.current));
        repaint();
    }
    void show_channels() {
        if (!desk.host.channels) return compare.setVisible(false);
        channels = desk.host.channels();
        compare.clear(juce::dontSendNotification);
        compare.addItem("Compare with...", 1);
        int chosen = 0;
        for (std::size_t i = 0; i < channels.size(); ++i) {
            compare.addItem(channels[i].name, static_cast<int>(i) + 2);
            if (channels[i].id == compared) chosen = static_cast<int>(i) + 1;
        }
        compare.setSelectedItemIndex(chosen, juce::dontSendNotification);
    }
    void listen(std::string_view id, const ParameterValue& value) {
        if (desk.host.listen) desk.host.listen(id, value);
        show_listening();
    }
    void show_listening() {
        const auto active = desk.host.listening ? desk.host.listening() : std::vector<DeviceParameter>{};
        const auto find = [&](std::string_view id) { return std::ranges::find(active, id, &DeviceParameter::id); };
        difference.setToggleState(find("difference") != active.end(), juce::dontSendNotification);
        equal.setToggleState(find("equal-loudness") != active.end(), juce::dontSendNotification);
        const auto alone = find("solo");
        soloed = alone == active.end() ? 0 : std::get<std::int32_t>(alone->value);
        solo.setToggleState(soloed == static_cast<std::int32_t>(desk.current + 1), juce::dontSendNotification);
    }
    void show_menu(std::size_t band) {
        juce::PopupMenu menu, forms, parts;
        const auto now = desk.band(band);
        for (std::size_t i = 0; i < shape_names.size(); ++i) forms.addItem(100 + static_cast<int>(i), shape_names[i], true, static_cast<std::size_t>(now.band.shape) == i);
        for (std::size_t i = 0; i < placement_names.size(); ++i) parts.addItem(200 + static_cast<int>(i), placement_names[i], true, static_cast<std::size_t>(now.placement) == i);
        menu.addSectionHeader("Band " + juce::String(band + 1));
        menu.addItem(1, "On", true, now.on);
        menu.addItem(2, "Solo", true, soloed == static_cast<std::int32_t>(band + 1));
        menu.addSubMenu("Shape", forms);
        menu.addSubMenu("Placement", parts);
        menu.addSeparator();
        menu.addItem(3, desk.chosen.size() > 1 ? "Remove chosen bands" : "Remove");
        menu.setLookAndFeel(&theme);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(screen).withMousePosition(),
            [view = juce::Component::SafePointer<EqualizerPanel>(this), band](int choice) {
                if (!view || !choice) return;
                auto& d = view->desk;
                std::map<std::size_t, double> wanted;
                if (choice == 1) wanted[index(band, on)] = d.value(band, on) != 0 ? 0 : 1;
                else if (choice == 2) view->listen("solo", view->soloed == static_cast<std::int32_t>(band + 1) ? std::int32_t{0} : static_cast<std::int32_t>(band + 1));
                else if (choice == 3) d.remove(d.chosen);
                else for (const auto at : d.chosen) wanted[index(at, choice < 200 ? shape : placement)] = choice % 100;
                if (!wanted.empty()) d.write(wanted);
            });
    }
    void timerCallback() override {
        // A stopped effect measures nothing, and its bands return.
        if (++rested > 6 && std::ranges::any_of(desk.moved, [](float moved) { return moved > 0; })) {
            desk.moved = {};
            movement.repaint();
        }
        screen.advance(1.f / 30);
    }
};
} // namespace

std::unique_ptr<ui::DevicePanel> make_equalizer_panel(ui::DevicePanelHost host) { return std::make_unique<EqualizerPanel>(std::move(host)); }

} // namespace kj::native
