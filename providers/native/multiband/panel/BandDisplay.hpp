#pragma once

#include "multiband/parameters.hpp"
#include "panel/analyzer.hpp"
#include "panel/level_screens.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

namespace kj::native::multiband_detail {

using Values = std::array<double, count>;
// Parameter positions with new values.
using Edits = std::vector<std::pair<std::size_t, double>>;

// The spectrum with its bands: their edges and gains can be dragged, and a line shows what the bands do at this moment.
class BandDisplay final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit BandDisplay(ui::Theme& appearance) : theme(appearance) {
        setTitle("Bands");
        setWantsKeyboardFocus(true);
        setTooltip("Click free space to add a band. Drag an edge or a band; Alt+drag a band for its range above, Alt+Shift+drag "
                   "for its range below. Right-click for more. Left/Right chooses a band. Up/Down changes output by 0.5 dB (Shift: 0.1 dB). Delete/Backspace removes it. Escape cancels a drag.");
    }

    // What the gestures ask for. A drag previews, then commits once or is taken back.
    std::function<void(const Edits&)> preview, commit;
    std::function<void()> cancel;
    std::function<void(std::size_t)> select;
    std::function<void(double low, double high)> add;
    std::function<void(std::size_t band, double frequency)> split;
    std::function<void(std::size_t band)> remove;

    void show(const Values& next, std::size_t chosen) {
        values = next;
        selected = chosen;
        if (!drag) scale_to_fit();
        repaint();
    }
    // The gain change of the dynamics of each band, after `mix`.
    void move(const std::array<float, bands>& changes) {
        if (std::exchange(live, changes) != changes) repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        const juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(getLocalBounds());
        well(g, theme, area);
        for (const double f : {20., 50., 100., 200., 500., 1'000., 2'000., 5'000., 10'000., 20'000.}) {
            g.setColour(theme.colors.grid);
            g.drawVerticalLine(juce::roundToInt(x_of(f)), 1, area.getBottom() - 1);
            ui::text(g, f >= 1'000 ? juce::String(juce::roundToInt(f / 1'000)) + "k" : juce::String(juce::roundToInt(f)),
                     {juce::roundToInt(x_of(f)) + 3, getHeight() - 15, 30, 13}, theme.colors.muted, 9.5f);
        }
        const auto lines = scale > 20 ? 10 : 6;
        for (int level = -lines * 3; level <= lines * 3; level += lines) {
            if (std::abs(level) >= scale) continue;
            g.setColour(level ? theme.colors.grid : theme.colors.line);
            g.drawHorizontalLine(juce::roundToInt(y_of(level)), 1, area.getRight() - 1);
            ui::text(g, (level > 0 ? "+" : "") + juce::String(level), {5, juce::roundToInt(y_of(level)) + 1, 30, 12}, theme.colors.muted, 9.5f);
        }
        spectrum(g, before, true);
        spectrum(g, after, false);
        for (std::size_t b = 0; b < bands; ++b) if (is_on(b)) paint_band(g, b);
        // What all bands do now.
        juce::Path line;
        for (int x = 0; x <= getWidth(); x += 2) {
            double sum = 0;
            for (std::size_t b = 0; b < bands; ++b)
                if (is_on(b)) sum += response(b, std::clamp(of(b, band_output) * values[wet] / 100 + live[b], -largest_change, largest_change), frequency_of(static_cast<float>(x)));
            const auto y = y_of(sum);
            if (x) line.lineTo(static_cast<float>(x), y); else line.startNewSubPath(0, y);
        }
        g.setColour(theme.colors.accent);
        g.strokePath(line, juce::PathStrokeType(2.0f));
        if (std::ranges::none_of(std::views::iota(std::size_t{0}, bands), [&](std::size_t b) { return is_on(b); }))
            ui::text(g, "Click to add a band", getLocalBounds(), theme.colors.muted, 13, false, juce::Justification::centred);
        g.setColour(hasKeyboardFocus(false) ? theme.colors.focus : theme.colors.line);
        g.drawRoundedRectangle(area.reduced(0.5f), 3.0f, 1.0f);
    }
    Trace before, after; // The sound in front of and behind the bands.
    void advance(float seconds) {
        before.advance(columns, seconds);
        after.advance(columns, seconds);
        if (before.visible() || after.visible() || std::exchange(sounding, false)) repaint();
        sounding = before.visible() || after.visible();
    }
    void resized() override {
        columns.resize(static_cast<std::size_t>(getWidth()) / column + 1);
        for (std::size_t i = 0; i < columns.size(); ++i) columns[i] = frequency_of(static_cast<float>(i * column));
    }

    float x_of(double frequency) const { return static_cast<float>(std::log(frequency / lowest_edge) / octaves * getWidth()); }
    double frequency_of(float x) const { return lowest_edge * std::exp(std::clamp(static_cast<double>(x) / std::max(1, getWidth()), 0., 1.) * octaves); }

    void mouseMove(const juce::MouseEvent& e) override { hover(e.position); }
    void mouseExit(const juce::MouseEvent&) override {
        hovered.reset();
        repaint();
    }
    void mouseDown(const juce::MouseEvent& e) override {
        hover(e.position);
        const auto band = band_at(e.position.x);
        if (e.mods.isPopupMenu()) {
            if (band) menu(*band, frequency_of(e.position.x));
            return;
        }
        if (hovered) begin({hovered->first, hovered->second ? Part::high : Part::low}, e.position);
        else if (band) {
            const auto part = !e.mods.isAltDown() ? Part::output : e.mods.isShiftDown() ? Part::below : Part::above;
            begin({*band, part}, e.position);
        }
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (!drag || (!drag->moved && e.getDistanceFromDragStart() < 3)) return;
        drag->moved = true;
        auto edits = drag->part == Part::low || drag->part == Part::high ? edge_edits(e.position.x) : gain_edits(e.position.y);
        values = drag->before;
        for (const auto& [index, value] : edits) values[index] = value;
        drag->edits = std::move(edits);
        if (preview) preview(drag->edits);
        repaint();
    }
    void mouseUp(const juce::MouseEvent& e) override {
        if (!drag) {
            // Free space, and not the end of a menu or of a drag that Escape ended.
            if (!e.mods.isPopupMenu() && !e.mouseWasDraggedSinceMouseDown() && !std::exchange(escaped, false) && !band_at(e.position.x)) add_at(frequency_of(e.position.x));
            return;
        }
        const auto done = *std::exchange(drag, std::nullopt);
        if (done.moved && commit) commit(done.edits);
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override {
        // Returns a gain to 0 dB.
        if (const auto band = band_at(e.position.x); band && !hovered && of(*band, band_output) != 0 && commit) commit({{at(*band, band_output), 0}});
    }
    bool keyPressed(const juce::KeyPress& key) override {
        const auto code = key.getKeyCode();
        if (code == juce::KeyPress::escapeKey && drag) {
            abandon();
            escaped = true;
            return true;
        }
        const auto order = in_order();
        if (order.empty() || drag) return false;
        const auto place = std::ranges::find(order, selected);
        if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) {
            const auto right = code == juce::KeyPress::rightKey;
            if (place == order.end()) select(right ? order.front() : order.back());
            else if (right && place + 1 != order.end()) select(*(place + 1));
            else if (!right && place != order.begin()) select(*(place - 1));
            return true;
        }
        if (place == order.end()) return false;
        if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey) {
            const auto step = key.getModifiers().isShiftDown() ? .1 : .5;
            commit({{at(selected, band_output), limited(at(selected, band_output), of(selected, band_output) + (code == juce::KeyPress::upKey ? step : -step))}});
            return true;
        }
        if (code != juce::KeyPress::deleteKey && code != juce::KeyPress::backspaceKey) return false;
        remove(selected);
        return true;
    }
    void focusGained(FocusChangeType) override { repaint(); }
    void focusLost(FocusChangeType) override { repaint(); }

    void abandon() {
        if (!drag) return;
        values = drag->before;
        drag.reset();
        if (cancel) cancel();
        repaint();
    }

private:
    enum class Part { low, high, output, above, below };
    struct Drag {
        std::size_t band;
        Part part;
        juce::Point<float> start{};
        Values before{};
        std::optional<std::size_t> neighbor{}; // The band that shares the edge.
        Edits edits{};
        bool moved{};
    };
    static inline const double octaves = std::log(highest_edge / lowest_edge);
    static constexpr double narrowest = 1.06; // A drag keeps this ratio between the edges of a band.
    static constexpr std::size_t column = 2; // Pixels of one level of the spectrum.

    ui::Theme& theme;
    std::vector<double> columns; // The frequencies between them.
    bool sounding{};
    Values values{};
    std::array<float, bands> live{};
    std::size_t selected{};
    double scale{15};
    std::optional<std::pair<std::size_t, bool>> hovered; // A band and whether its upper edge is meant.
    std::optional<Drag> drag;
    bool escaped{};

    double of(std::size_t band, Field field) const { return values[at(band, field)]; }
    bool is_on(std::size_t band) const { return of(band, on) != 0; }
    static double limited(std::size_t index, double value) { return std::clamp(value, parameters()[index].minimum, parameters()[index].maximum); }
    double response(std::size_t band, double gain, double frequency) const {
        return band_response(order_of(values[slope]), of(band, low), of(band, high), gain, frequency);
    }
    float y_of(double decibels) const { return static_cast<float>(getHeight() * (.5 - decibels / (2 * scale))); }
    std::vector<std::size_t> in_order() const {
        std::vector<std::size_t> order;
        for (std::size_t b = 0; b < bands; ++b) if (is_on(b)) order.push_back(b);
        std::ranges::sort(order, {}, [&](std::size_t b) { return of(b, low); });
        return order;
    }
    std::optional<std::size_t> band_at(float x) const {
        const auto f = frequency_of(x);
        for (std::size_t b = 0; b < bands; ++b) if (is_on(b) && f >= of(b, low) && f <= of(b, high)) return b;
        return {};
    }
    void scale_to_fit() {
        double largest = 0;
        for (std::size_t b = 0; b < bands; ++b)
            if (is_on(b)) for (const auto range : {0., of(b, above_range), of(b, below_range)}) largest = std::max(largest, std::abs(of(b, band_output) + range));
        scale = largest <= 13 ? 15 : 34;
    }

    void spectrum(juce::Graphics& g, const Trace& trace, bool filled) const {
        if (!trace.visible()) return;
        juce::Path path;
        for (std::size_t i = 0; i < trace.levels.size(); ++i) {
            // Raised by 3 dB per octave around 1 kHz, so that music looks about level.
            const auto level = trace.levels[i] + 3 * static_cast<float>(std::log2(columns[i] / 1'000));
            const juce::Point<float> at(static_cast<float>(i * column), juce::jlimit(1.0f, static_cast<float>(getHeight()), static_cast<float>(getHeight()) * (level / -90)));
            if (i) path.lineTo(at); else path.startNewSubPath(at);
        }
        if (filled) {
            path.lineTo(static_cast<float>(getWidth()), static_cast<float>(getHeight()));
            path.lineTo(0, static_cast<float>(getHeight()));
            path.closeSubPath();
            g.setColour(theme.colors.muted.withAlpha(0.22f));
            g.fillPath(path);
        } else {
            g.setColour(theme.colors.meter.withAlpha(0.6f));
            g.strokePath(path, juce::PathStrokeType(1.1f));
        }
    }

    void paint_band(juce::Graphics& g, std::size_t b) {
        const auto left = x_of(of(b, low)), right = x_of(of(b, high));
        const bool chosen = b == selected;
        g.setColour(theme.colors.ink.withAlpha(chosen ? 0.09f : 0.035f));
        g.fillRect(left, 1.0f, right - left, static_cast<float>(getHeight() - 2));
        // Where each side can take the band.
        const auto base = of(b, band_output);
        const auto shade = [&](double range, juce::Colour colour) {
            if (range == 0) return;
            juce::Path shape;
            const auto from = std::max(0, juce::roundToInt(left) - 60), to = std::min(getWidth(), juce::roundToInt(right) + 60);
            for (int x = from; x <= to; x += 3) {
                const auto y = y_of(response(b, base + range, frequency_of(static_cast<float>(x))));
                if (x == from) shape.startNewSubPath(static_cast<float>(x), y); else shape.lineTo(static_cast<float>(x), y);
            }
            for (int x = to; x >= from; x -= 3) shape.lineTo(static_cast<float>(x), y_of(response(b, base, frequency_of(static_cast<float>(x)))));
            shape.closeSubPath();
            g.setColour(colour.withAlpha(chosen ? 0.26f : 0.13f));
            g.fillPath(shape);
        };
        shade(of(b, above_range), theme.colors.focus);
        shade(of(b, below_range), theme.colors.accent);
        for (const bool upper : {false, true}) {
            const auto x = upper ? right : left;
            const bool lit = hovered && hovered->first == b && hovered->second == upper;
            g.setColour(lit ? theme.colors.focus : chosen ? theme.colors.ink.withAlpha(0.6f) : theme.colors.muted.withAlpha(0.5f));
            g.fillRect(std::clamp(x, 1.0f, static_cast<float>(getWidth()) - 2) - (lit ? 1.0f : 0.5f), 1.0f, lit ? 2.0f : 1.0f, static_cast<float>(getHeight() - 2));
        }
        const auto centre = (left + right) / 2;
        const auto handle = juce::Rectangle<float>(10, 10).withCentre({centre, y_of(base)});
        g.setColour(chosen ? theme.colors.ink : theme.colors.muted);
        g.fillEllipse(handle);
        g.setColour(theme.colors.well);
        g.fillEllipse(handle.reduced(2.5f));
        const auto part = static_cast<int>(of(b, target));
        const auto space = juce::Rectangle<int>(juce::roundToInt(left) + 5, 5, std::max(0, juce::roundToInt(right - left) - 10), 14);
        ui::text(g, juce::String(b + 1) + (part == 1 ? " Mid" : part == 2 ? " Side" : ""), space, chosen ? theme.colors.ink : theme.colors.muted, 11, true);
        if (std::abs(live[b]) >= 0.05f && space.getWidth() > 60)
            ui::text(g, (live[b] > 0 ? "+" : "") + juce::String(live[b], 1) + " dB", space, live[b] < 0 ? theme.colors.focus : theme.colors.accent, 10.5f, false,
                     juce::Justification::centredRight);
    }

    void hover(juce::Point<float> place) {
        std::optional<std::pair<std::size_t, bool>> found;
        float nearest = 5;
        // At a shared edge the chosen band wins, so its edge can be reached.
        for (std::size_t b = 0; b < bands; ++b)
            if (is_on(b)) for (const bool upper : {false, true}) {
                const auto distance = std::abs(place.x - x_of(of(b, upper ? high : low))) - (b == selected ? 0.5f : 0.0f);
                if (distance < nearest) { nearest = distance; found = {b, upper}; }
            }
        setMouseCursor(found ? juce::MouseCursor::LeftRightResizeCursor : band_at(place.x) ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::PointingHandCursor);
        if (std::exchange(hovered, found) != found) repaint();
    }
    void begin(std::pair<std::size_t, Part> what, juce::Point<float> start) {
        escaped = false;
        select(what.first);
        drag = Drag{what.first, what.second, start, values};
        if (what.second != Part::low && what.second != Part::high) return;
        const bool upper = what.second == Part::high;
        for (std::size_t b = 0; b < bands; ++b)
            if (b != what.first && is_on(b) && std::abs(std::log(of(b, upper ? low : high) / of(what.first, upper ? high : low))) < 1e-5) drag->neighbor = b;
    }
    Edits edge_edits(float x) const {
        const auto& from = drag->before;
        const bool upper = drag->part == Part::high;
        const auto band = drag->band;
        const auto edge = upper ? high : low, facing = upper ? low : high;
        const auto value = [&](std::size_t b, Field field) { return from[at(b, field)]; };
        auto place = value(band, edge) * frequency_of(x) / frequency_of(drag->start.x);
        // Between the other edge of this band and the next thing on the other side.
        auto lowest = upper ? value(band, low) * narrowest : lowest_edge, highest = upper ? highest_edge : value(band, high) / narrowest;
        std::optional<double> wall;
        for (std::size_t b = 0; b < bands; ++b) {
            if (b == band || value(b, on) == 0) continue;
            const bool beyond = upper ? value(b, low) > value(band, low) : value(b, low) < value(band, low);
            if (!beyond) continue;
            const auto limit = drag->neighbor == b ? (upper ? value(b, high) / narrowest : value(b, low) * narrowest) : value(b, facing);
            if (upper ? limit < highest : limit > lowest) {
                (upper ? highest : lowest) = limit;
                wall = drag->neighbor == b ? std::nullopt : std::optional(limit);
            }
        }
        place = std::clamp(place, std::min(lowest, highest), std::max(lowest, highest));
        const auto near = [&](double other) { return std::abs(x_of(place) - x_of(other)) < 6; };
        if (wall && near(*wall)) place = *wall; // Meets its neighbor.
        else {
            place = std::round(place * 100) / 100;
            if (!wall && !drag->neighbor && near(upper ? highest_edge : lowest_edge)) place = upper ? highest_edge : lowest_edge;
        }
        Edits edits{{at(band, edge), place}};
        if (drag->neighbor) edits.push_back({at(*drag->neighbor, facing), place});
        return edits;
    }
    Edits gain_edits(float y) const {
        const auto field = drag->part == Part::output ? band_output : drag->part == Part::above ? above_range : below_range;
        const auto index = at(drag->band, field);
        auto value = drag->before[index] + (drag->start.y - y) / getHeight() * 2 * scale;
        value = std::round(value * 10) / 10;
        if (std::abs(value) < 0.25) value = 0;
        return {{index, limited(index, value)}};
    }
    void add_at(double frequency) {
        auto from = lowest_edge, to = highest_edge;
        for (std::size_t b = 0; b < bands; ++b)
            if (is_on(b)) {
                if (of(b, high) <= frequency) from = std::max(from, of(b, high));
                if (of(b, low) >= frequency) to = std::min(to, of(b, low));
            }
        // An octave to each side, or up to a wall that is almost as near.
        constexpr double side = 2, reach = 2.6;
        const auto low_place = frequency / from < reach ? from : std::round(frequency / side), high_place = to / frequency < reach ? to : std::round(frequency * side);
        if (add && in_order().size() < bands && high_place > low_place * narrowest) add(low_place, high_place);
    }
    void menu(std::size_t band, double frequency) {
        select(band);
        juce::PopupMenu items;
        items.addItem(1, "Split Here", in_order().size() < bands);
        items.addItem(2, "Remove Band");
        items.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(),
                            [view = juce::Component::SafePointer<BandDisplay>(this), band, frequency](int chosen) {
                                if (view && chosen == 1) view->split(band, std::round(frequency));
                                if (view && chosen == 2) view->remove(band);
                            });
    }
};

} // namespace kj::native::multiband_detail
