#pragma once

#include "../theme/Theme.hpp"

#include <kj/assets.hpp>
#include <kj/devices.hpp>

namespace kj::ui {

// Generic waveform with draggable markers for parameters that declare a position within one
// audio binding (ParameterDescriptor::binding). It knows nothing about the provider: the
// descriptor range maps linearly onto the bound source frames.
class SourceMarkers final : public juce::Component {
public:
    struct Marker {
        const ParameterDescriptor* descriptor;
        double value;
    };

    explicit SourceMarkers(Theme& appearance) : theme(appearance) {
        setWantsKeyboardFocus(false);
        setRepaintsOnMouseActivity(true);
    }

    void show(std::shared_ptr<const AudioAssetContent> source, std::vector<Marker> next) {
        if (source != content) view_first = 0, view_last = 1;
        content = std::move(source);
        if (!dragging) markers = std::move(next);
        repaint();
    }

    bool has_markers() const noexcept { return !markers.empty(); }

    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        g.setColour(theme.colors.well);
        g.fillRect(area);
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
        // The first region (the played part) stays bright; the rest of the source is dimmed.
        if (!regions.empty()) {
            const auto from = x_of(std::get<0>(regions.front())), to = x_of(std::get<1>(regions.front()));
            g.setColour(theme.colors.backdrop.withAlpha(0.62f));
            if (from > area.getX()) g.fillRect(juce::Rectangle<float>(area.getX(), area.getY(), from - area.getX(), area.getHeight()));
            if (to < area.getRight()) g.fillRect(juce::Rectangle<float>(to, area.getY(), area.getRight() - to, area.getHeight()));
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
                                           top ? lane : getHeight() - 13 - lane, 110, 13);
            text(g, label, box, active ? theme.colors.focus : theme.colors.muted, 10.5f, false,
                 left ? juce::Justification::centredRight : juce::Justification::centredLeft);
        }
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
        dragged = nearest(event.position.x);
        dragging = dragged >= 0;
        if (dragging && on_drag_start) on_drag_start();
    }

    void mouseDrag(const juce::MouseEvent& event) override {
        if (!dragging) return;
        auto& marker = markers[static_cast<std::size_t>(dragged)];
        marker.value = quantize(*marker.descriptor, fraction_at(event.position.x));
        repaint();
    }

    void mouseUp(const juce::MouseEvent&) override {
        if (!std::exchange(dragging, false)) return;
        const auto& marker = markers[static_cast<std::size_t>(dragged)];
        if (on_commit) on_commit(*marker.descriptor, marker.value);
    }

    void mouseDoubleClick(const juce::MouseEvent&) override {
        view_first = 0, view_last = 1;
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

private:
    Theme& theme;
    std::shared_ptr<const AudioAssetContent> content;
    std::vector<Marker> markers;
    double view_first{}, view_last{1};
    int hovered{-1}, dragged{-1};
    bool dragging{};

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
        return best;
    }
};

} // namespace kj::ui
