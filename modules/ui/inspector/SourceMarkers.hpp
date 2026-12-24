#pragma once

#include "DeviceControl.hpp"

#include <kj/assets.hpp>
#include <kj/devices.hpp>

namespace kj::ui {

// Generic waveform with draggable markers for parameters that declare a position within one
// audio binding (ParameterDescriptor::binding). It knows nothing about the provider: the
// descriptor range maps linearly onto the bound source frames. It can also draw the notes heard in the source and
// the places that divide it (ADR-062): drag a division to move it, Alt+click to add one, double-click to remove one.
class SourceMarkers final : public juce::Component {
public:
    struct Marker {
        const ParameterDescriptor* descriptor;
        double value;
    };
    // A note over the waveform, in fractions of the source, at a MIDI pitch.
    struct Note {
        double first, last, pitch;
    };

    // A named stretch, such as a key, in fractions of the source.
    struct Section {
        double first, last;
        juce::String name;
    };

    explicit SourceMarkers(Theme& appearance) : theme(appearance) {
        setWantsKeyboardFocus(false);
        setRepaintsOnMouseActivity(true);
    }

    void show(std::shared_ptr<const AudioAssetContent> source, std::vector<Marker> next) {
        if (source != content) view_first = part.first, view_last = part.second;
        content = std::move(source);
        if (!dragging) markers = std::move(next);
        repaint();
    }

    void show_notes(std::vector<Note> next) {
        notes = std::move(next);
        repaint();
    }

    void show_sections(std::vector<Section> next) {
        sections = std::move(next);
        repaint();
    }

    // Beats in fractions of the source: the first beat of a bar, the length of a beat, and beats per bar. 0 hides them.
    void show_beats(double first, double beat, unsigned per_bar) {
        grid = {first, beat, per_bar};
        repaint();
    }

    // A strip under the waveform with the stretches that clash, in fractions of the source. A click tells which one.
    void show_clashes(std::vector<std::pair<double, double>> next, bool shown) {
        clashes = std::move(next);
        strip = shown ? 12 : 0;
        repaint();
    }

    // Without markers, the part that plays: the view opens on it and dims the rest.
    void show_part(double first, double last) {
        if (part == std::pair{first, last}) return;
        part = {first, last};
        view_first = first, view_last = last;
        repaint();
    }

    // Fractions of the source in increasing order. Proposed ones are not part of the project yet.
    void show_divisions(std::vector<double> places, bool unsaved) {
        if (dragging) return;
        divisions = std::move(places);
        proposed = unsaved;
        repaint();
    }

    const std::vector<double>& shown_divisions() const noexcept { return divisions; }
    bool has_markers() const noexcept { return !markers.empty(); }

    // The first region that two markers bound is the part that plays.
    std::pair<double, double> played() const {
        const auto regions = pairs();
        return regions.empty() ? part : std::pair{std::get<0>(regions.front()), std::get<1>(regions.front())};
    }

    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().withTrimmedBottom(strip).toFloat();
        g.setColour(theme.colors.well);
        g.fillRect(area);
        paint_beats(g, area);
        g.setColour(theme.colors.line);
        g.drawRect(area, 1.0f);
        const auto wave = area.reduced(2, 26);
        g.drawHorizontalLine(static_cast<int>(wave.getCentreY()), wave.getX(), wave.getRight());
        if (!content || content->metadata().frames == 0) {
            text(g, "Assign a sample to edit its markers", getLocalBounds(), theme.colors.muted, 12, false,
                 juce::Justification::centred);
            return;
        }
        const auto& metadata = content->metadata();
        const auto frames = static_cast<double>(metadata.frames);
        const auto columns = std::max(1, static_cast<int>(wave.getWidth()));
        const auto regions = pairs();
        // Later regions (such as a loop) are tinted behind the waveform.
        for (std::size_t r = 1; r < regions.size(); ++r) {
            const auto [from, to, name] = regions[r];
            if (from <= 0 && to >= 1) continue; // Spanning the whole source, it marks nothing.
            const auto left = std::max(area.getX(), x_of(from)), right = std::min(area.getRight(), x_of(to));
            if (right <= left) continue;
            g.setColour(theme.colors.danger.withAlpha(0.18f));
            g.fillRect(juce::Rectangle<float>(left, area.getY(), right - left, area.getHeight()));
            g.setColour(theme.colors.danger);
            g.fillRect(juce::Rectangle<float>(left, area.getBottom() - 3, right - left, 3.0f));
            text(g, name, juce::Rectangle<float>(left + 4, area.getBottom() - 30, 120, 14).toNearestInt(),
                 theme.colors.danger.brighter(0.3f), 11, true);
        }
        const auto half = wave.getHeight() / 2;
        g.setColour(theme.colors.ink.withAlpha(0.82f));
        for (int x = 0; x < columns; ++x) {
            const auto first = static_cast<std::uint64_t>(frames * position(view_first + (view_last - view_first) * x / columns));
            const auto last = std::max(first + 1, static_cast<std::uint64_t>(
                frames * position(view_first + (view_last - view_first) * (x + 1) / columns)));
            float low = 0, high = 0;
            for (unsigned channel = 0; channel < metadata.channels; ++channel) {
                const auto summary = content->summarize(channel, first, last);
                low = std::min(low, summary.low);
                high = std::max(high, summary.high);
            }
            const auto px = wave.getX() + static_cast<float>(x);
            g.drawVerticalLine(static_cast<int>(px), wave.getCentreY() - std::clamp(high, -1.0f, 1.0f) * half,
                               wave.getCentreY() - std::clamp(low, -1.0f, 1.0f) * half + 1.0f);
        }
        // The played part stays bright; the rest of the source is dimmed.
        {
            const auto from = x_of(played().first), to = x_of(played().second);
            g.setColour(theme.colors.backdrop.withAlpha(0.62f));
            if (from > area.getX()) g.fillRect(juce::Rectangle<float>(area.getX(), area.getY(), from - area.getX(), area.getHeight()));
            if (to < area.getRight()) g.fillRect(juce::Rectangle<float>(to, area.getY(), area.getRight() - to, area.getHeight()));
        }
        paint_notes(g, wave);
        for (std::size_t i = 0; i < sections.size(); ++i) {
            const auto left = std::max(area.getX(), x_of(sections[i].first)), right = std::min(area.getRight(), x_of(sections[i].last));
            if (right <= left) continue;
            const juce::Rectangle<float> band(left, area.getBottom() - 24, right - left - 1, 13);
            g.setColour(theme.colors.focus.withAlpha(i % 2 ? 0.28f : 0.45f));
            g.fillRoundedRectangle(band, 2.0f);
            text(g, sections[i].name, band.toNearestInt().reduced(4, 0), theme.colors.ink, 10.5f, true, juce::Justification::centred);
        }
        for (std::size_t i = 0; i < divisions.size(); ++i) {
            const auto x = x_of(divisions[i]);
            if (x < area.getX() - 1 || x > area.getRight() + 1) continue;
            const bool active = static_cast<int>(markers.size() + i) == (dragging ? dragged : hovered);
            g.setColour(active ? theme.colors.focus : theme.colors.accent.brighter(proposed ? 0.5f : 0.1f));
            if (proposed) {
                constexpr float dashes[]{4.0f, 3.0f};
                g.drawDashedLine({x, wave.getY(), x, wave.getBottom()}, dashes, 2, active ? 2.0f : 1.5f);
            } else {
                g.drawLine(x, wave.getY(), x, wave.getBottom(), active ? 2.0f : 1.5f);
            }
            juce::Path handle;
            handle.addTriangle(x - 4.5f, wave.getY(), x + 4.5f, wave.getY(), x, wave.getY() + 7);
            g.fillPath(handle);
        }
        for (std::size_t i = 0; i < markers.size(); ++i) {
            const auto x = x_of(fraction(markers[i]));
            if (x < area.getX() - 1 || x > area.getRight() + 1) continue;
            const bool active = static_cast<int>(i) == (dragging ? dragged : hovered);
            g.setColour(active ? theme.colors.focus : theme.colors.ink.withAlpha(0.85f));
            g.drawLine(x, area.getY(), x, area.getBottom(), active ? 2.0f : 1.0f);
            const auto label = juce::String(std::string(markers[i].descriptor->label));
            const auto top = i % 2 == 0;
            // Labels sit beside their line, on the side with room.
            const bool left = x > static_cast<float>(getWidth()) - 116;
            const auto lane = static_cast<int>(i / 2) * 12;
            const juce::Rectangle<int> box(left ? static_cast<int>(x) - 113 : static_cast<int>(x) + 3,
                                           top ? lane : getHeight() - strip - 13 - lane, 110, 13);
            text(g, label, box, active ? theme.colors.focus : theme.colors.muted, 10.5f, false,
                 left ? juce::Justification::centredRight : juce::Justification::centredLeft);
        }
        paint_clashes(g);
        if (view_last - view_first < 1)
            text(g, juce::String(1 / (view_last - view_first), 1) + "x", getLocalBounds().reduced(4, 0).removeFromTop(13),
                 theme.colors.muted, 10.5f, false, juce::Justification::centredRight);
    }

    void mouseMove(const juce::MouseEvent& event) override {
        const auto next = nearest(event.position.x);
        if (next != hovered) hovered = next, repaint();
        setMouseCursor(next >= 0 ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
    }

    void mouseExit(const juce::MouseEvent&) override { hovered = -1; repaint(); }

    void mouseDown(const juce::MouseEvent& event) override {
        moved = false;
        if (strip && event.position.y >= static_cast<float>(getHeight() - strip)) {
            const auto at = fraction_at(event.position.x), reach = 4 * (view_last - view_first) / std::max(1, getWidth());
            const auto found = std::ranges::find_if(clashes, [&](const auto& clash) { return at >= clash.first - reach && at <= clash.second + reach; });
            if (found != clashes.end() && on_clash) on_clash(static_cast<std::size_t>(found - clashes.begin()));
            return;
        }
        if (event.mods.isAltDown() && on_divisions && content) {
            if (on_drag_start && !proposed) on_drag_start();
            divisions.insert(std::ranges::upper_bound(divisions, fraction_at(event.position.x)), fraction_at(event.position.x));
            on_divisions(divisions);
            return;
        }
        dragged = nearest(event.position.x);
        dragging = dragged >= 0;
        if (dragging && on_drag_start && !dragged_division()) on_drag_start();
    }

    void mouseDrag(const juce::MouseEvent& event) override {
        if (!dragging) return;
        const bool started = !std::exchange(moved, true);
        if (const auto division = dragged_division()) {
            if (started && on_drag_start && !proposed) on_drag_start(); // A click alone changes nothing.
            divisions[*division] = fraction_at(event.position.x);
            repaint();
            return;
        }
        auto& marker = markers[static_cast<std::size_t>(dragged)];
        marker.value = quantize(*marker.descriptor, fraction_at(event.position.x));
        if (on_move) on_move(*marker.descriptor, marker.value);
        repaint();
    }

    void mouseUp(const juce::MouseEvent&) override {
        if (!std::exchange(dragging, false)) return;
        if (dragged_division()) {
            std::ranges::sort(divisions);
            if (moved && on_divisions) on_divisions(divisions);
            return;
        }
        const auto& marker = markers[static_cast<std::size_t>(dragged)];
        if (on_commit) on_commit(*marker.descriptor, marker.value);
    }

    void mouseDoubleClick(const juce::MouseEvent& event) override {
        dragging = false;
        dragged = nearest(event.position.x);
        if (const auto division = dragged_division(); division && on_divisions) {
            if (on_drag_start && !proposed) on_drag_start();
            divisions.erase(divisions.begin() + static_cast<std::ptrdiff_t>(*division));
            hovered = -1;
            on_divisions(divisions);
            return;
        }
        view_first = part.first, view_last = part.second;
        repaint();
    }

    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override {
        const auto width = view_last - view_first;
        if (event.mods.isShiftDown() || std::abs(wheel.deltaX) > std::abs(wheel.deltaY)) {
            const auto delta = (std::abs(wheel.deltaX) > 0 ? -wheel.deltaX : -wheel.deltaY) * width;
            view_first = std::clamp(view_first + delta, 0.0, 1 - width);
            view_last = view_first + width;
        } else {
            const auto anchor = fraction_at(event.position.x);
            const auto next = std::clamp(width * (wheel.deltaY > 0 ? 0.8 : 1.25), minimum_width(), 1.0);
            const auto ratio = (anchor - view_first) / width;
            view_first = std::clamp(anchor - ratio * next, 0.0, 1 - next);
            view_last = view_first + next;
        }
        repaint();
    }

    std::function<void()> on_drag_start;
    std::function<void(const ParameterDescriptor&, double)> on_commit;
    std::function<void(const ParameterDescriptor&, double)> on_move; // While a marker is dragged
    std::function<void(std::size_t)> on_clash;
    std::function<void(std::vector<double>)> on_divisions; // Unset when the provider has none.

private:
    Theme& theme;
    std::shared_ptr<const AudioAssetContent> content;
    std::vector<Marker> markers;
    double view_first{}, view_last{1};
    int hovered{-1}, dragged{-1};
    bool dragging{}, moved{}, proposed{};
    std::vector<Note> notes;
    std::vector<Section> sections;
    std::pair<double, double> part{0.0, 1.0};
    std::vector<double> divisions;
    struct Beats {
        double first{}, beat{};
        unsigned per_bar{4};
    };
    Beats grid;
    std::vector<std::pair<double, double>> clashes;
    int strip{};

    void paint_beats(juce::Graphics& g, juce::Rectangle<float> area) const {
        if (!(grid.beat > 0)) return;
        const auto apart = [&](double step) { return step / (view_last - view_first) * area.getWidth(); };
        // Beats that would touch leave only their bars, then every second, fourth or eighth bar.
        auto step = apart(grid.beat) >= 5 ? 1.0 : static_cast<double>(std::max(1u, grid.per_bar));
        while (apart(grid.beat * step) < 5) step *= 2;
        for (auto i = std::ceil((view_first - grid.first) / (grid.beat * step)) * step; grid.first + grid.beat * i <= view_last; i += step) {
            const bool bar = std::fmod(i, grid.per_bar) == 0;
            g.setColour(theme.colors.focus.withAlpha(bar ? 0.5f : 0.2f));
            g.fillRect(juce::Rectangle<float>(x_of(grid.first + grid.beat * i), area.getY() + 14, 1, area.getHeight() - 28));
        }
    }

    void paint_clashes(juce::Graphics& g) const {
        if (!strip) return;
        const auto lane = getLocalBounds().removeFromBottom(strip - 2).toFloat();
        g.setColour(theme.colors.well);
        g.fillRect(lane);
        g.setColour(theme.colors.line);
        g.drawRect(lane, 1);
        for (const auto& [from, to] : clashes) {
            const auto left = std::max(lane.getX(), x_of(from)), right = std::min(lane.getRight(), x_of(to));
            if (right < left) continue;
            g.setColour(theme.colors.danger);
            g.fillRect(juce::Rectangle<float>(left, lane.getY() + 1, std::max(3.0f, right - left), lane.getHeight() - 2));
        }
    }

    std::optional<std::size_t> dragged_division() const {
        const auto index = static_cast<std::size_t>(std::max(dragged, 0));
        if (dragged < 0 || index < markers.size() || index - markers.size() >= divisions.size()) return std::nullopt;
        return index - markers.size();
    }

    // A small piano roll over the waveform, scaled to the notes it holds.
    void paint_notes(juce::Graphics& g, juce::Rectangle<float> wave) const {
        if (notes.empty()) return;
        const auto [low, high] = std::ranges::minmax(notes, {}, &Note::pitch);
        const auto middle = (low.pitch + high.pitch) / 2, span = std::max(12.0, high.pitch - low.pitch + 2);
        const auto height = std::clamp(wave.getHeight() / static_cast<float>(span), 4.0f, 11.0f);
        for (const auto& note : notes) {
            const auto left = std::max(wave.getX(), x_of(note.first)), right = std::min(wave.getRight(), x_of(note.last));
            if (right <= left) continue;
            const auto y = wave.getCentreY() - static_cast<float>((note.pitch - middle) / span) * (wave.getHeight() - height);
            const juce::Rectangle<float> bar(left, y - height / 2, std::max(2.0f, right - left - 1), height);
            g.setColour(theme.colors.backdrop.withAlpha(0.8f));
            g.fillRoundedRectangle(bar.expanded(1), 2.0f);
            g.setColour(theme.colors.focus.withAlpha(0.9f));
            g.fillRoundedRectangle(bar, 2.0f);
            if (bar.getWidth() >= 24)
                text(g, note_name(std::clamp(juce::roundToInt(note.pitch), 0, 127)),
                     bar.withY(bar.getY() - 12).withHeight(12).toNearestInt(), theme.colors.ink, 10, true);
        }
    }

    static double position(double value) { return std::clamp(value, 0.0, 1.0); }

    // Two markers of one group bound a region, named by the first word their labels share.
    std::vector<std::tuple<double, double, juce::String>> pairs() const {
        std::vector<std::tuple<double, double, juce::String>> result;
        std::vector<std::string_view> seen;
        for (std::size_t i = 0; i < markers.size(); ++i) {
            const auto group = markers[i].descriptor->group;
            if (group.empty() || std::ranges::find(seen, group) != seen.end()) continue;
            seen.push_back(group);
            for (auto j = i + 1; j < markers.size(); ++j) {
                if (markers[j].descriptor->group != group) continue;
                const auto a = fraction(markers[i]), b = fraction(markers[j]);
                const auto first = juce::String(std::string(markers[i].descriptor->label)).upToFirstOccurrenceOf(" ", false, false);
                const auto second = juce::String(std::string(markers[j].descriptor->label)).upToFirstOccurrenceOf(" ", false, false);
                result.emplace_back(std::min(a, b), std::max(a, b), first == second ? first : juce::String(std::string(group)));
                break;
            }
        }
        return result;
    }

    double minimum_width() const {
        // Allow zooming down to about one frame per pixel.
        const auto frames = content ? static_cast<double>(content->metadata().frames) : 1.0;
        return std::min(1.0, std::max(1e-6, getWidth() / std::max(1.0, frames)));
    }

    static double fraction(const Marker& marker) {
        const auto& d = *marker.descriptor;
        return (marker.value - d.minimum) / (d.maximum - d.minimum);
    }

    static double quantize(const ParameterDescriptor& d, double fraction_value) {
        auto value = d.minimum + position(fraction_value) * (d.maximum - d.minimum);
        if (d.kind == ParameterKind::integer) value = std::round(value);
        return std::clamp(value, d.minimum, d.maximum);
    }

    float x_of(double fraction_value) const {
        const auto area = getLocalBounds().toFloat().reduced(2, 0);
        return area.getX() + static_cast<float>((fraction_value - view_first) / (view_last - view_first)) * area.getWidth();
    }

    double fraction_at(float x) const {
        const auto area = getLocalBounds().toFloat().reduced(2, 0);
        return position(view_first + (view_last - view_first) * (x - area.getX()) / std::max(1.0f, area.getWidth()));
    }

    int nearest(float x) const {
        int best = -1;
        float distance = 7;
        for (std::size_t i = 0; i < markers.size(); ++i) {
            const auto d = std::abs(x_of(fraction(markers[i])) - x);
            if (d < distance) distance = d, best = static_cast<int>(i);
        }
        if (on_divisions)
            for (std::size_t i = 0; i < divisions.size(); ++i)
                if (const auto d = std::abs(x_of(divisions[i]) - x); d < distance)
                    distance = d, best = static_cast<int>(markers.size() + i);
        return best;
    }
};

} // namespace kj::ui
