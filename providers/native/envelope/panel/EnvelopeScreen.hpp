#pragma once

#include "envelope/shape.hpp"
#include "inspector/DeviceControl.hpp"
#include "panel/level_screens.hpp"

#include <functional>
#include <map>
#include <string>

namespace kj::native::envelope_detail {

// The envelope to drag. Each stage of an ADSR has a fixed room, which opens faster than its knob so that short stages can be
// seen. A drawn line fills the screen.
class EnvelopeScreen final : public juce::Component, public juce::SettableTooltipClient {
public:
    using Changes = std::vector<std::pair<std::string, ParameterValue>>;
    std::function<void(const Changes&)> preview; // Heard, not committed. Nothing takes it back.
    std::function<void(const Changes&)> commit;
    std::function<void(Point)> add;
    std::function<void(std::size_t, Point)> move;
    std::function<void(std::size_t)> remove;

    EnvelopeScreen(ui::Theme& appearance, std::span<const ParameterDescriptor> list) : theme(appearance), parameters(list) {
        setTitle("Envelope display");
    }

    // The values that sound now, by parameter, and the drawn line.
    void show(std::map<std::string, double, std::less<>> next, Points line) {
        if (held.empty()) values = std::move(next);
        if (!dragged) points = std::move(line);
        const bool drawing = drawn();
        setTooltip(drawing ? "Drag a point, or a line up and down to bend it. Double-click adds or removes a point."
                           : "Drag the corners, or a line up and down to bend it");
        if (!drawing) dragged.reset();
        repaint();
    }
    void place(float next) {
        if (std::abs(next - level) > 0.003f) { level = next; repaint(); }
    }

    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        well(g, theme, area);
        g.setColour(theme.colors.grid);
        for (int i = 1; i < 4; ++i) g.drawHorizontalLine(juce::roundToInt(y(0.25 * i)), area.getX() + 1, area.getRight() - 1);
        if (drawn())
            for (int i = 1; i < 8; ++i) g.drawVerticalLine(juce::roundToInt(x(i / 8.)), area.getY() + 1, area.getBottom() - 1);

        juce::Path line;
        const auto list = corners();
        line.startNewSubPath(list[0].at);
        for (std::size_t i = 1; i < list.size(); ++i)
            for (int part = 1; part <= 24; ++part) line.lineTo(between(list[i - 1], list[i], part / 24.));
        auto below = line;
        below.lineTo(list.back().at.x, y(0));
        below.lineTo(list.front().at.x, y(0));
        below.closeSubPath();
        g.setColour(theme.colors.accent.withAlpha(0.16f));
        g.fillPath(below);
        g.setColour(theme.colors.accent);
        g.strokePath(line, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved));

        // Where the envelope is now.
        if (level >= 0) {
            g.setColour(theme.colors.focus.withAlpha(0.8f));
            g.drawHorizontalLine(juce::roundToInt(y(level)), area.getX() + 1, area.getRight() - 1);
        }
        const auto lit = held.empty() && !dragged ? hover : grip;
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (!list[i].handle) continue;
            const bool bright = lit.kind == Grip::corner && lit.index == i;
            const auto dot = juce::Rectangle<float>(bright ? 11.0f : 9.0f, bright ? 11.0f : 9.0f).withCentre(list[i].at);
            g.setColour(theme.colors.well);
            g.fillEllipse(dot);
            g.setColour(bright ? theme.colors.focus : theme.colors.accent);
            g.drawEllipse(dot, 2.0f);
        }
        if (lit.kind == Grip::line) {
            g.setColour(theme.colors.focus);
            g.fillEllipse(juce::Rectangle<float>(6, 6).withCentre(between(list[lit.index - 1], list[lit.index], 0.5)));
        }
        rim(g, theme, area);
    }

    void mouseMove(const juce::MouseEvent& event) override {
        const auto next = find(event.position);
        if (next != hover) { hover = next; repaint(); }
        setMouseCursor(next.kind == Grip::none ? juce::MouseCursor::NormalCursor
                       : next.kind == Grip::line ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::PointingHandCursor);
    }
    void mouseExit(const juce::MouseEvent&) override { hover = {}; repaint(); }
    void mouseDown(const juce::MouseEvent& event) override {
        grip = event.mods.isLeftButtonDown() ? find(event.position) : Grip{};
        start = grip.kind == Grip::line ? (drawn() ? points[grip.index - 1].curve : value(curve_of(grip.index))) : 0;
    }
    void mouseDrag(const juce::MouseEvent& event) override {
        if (grip.kind == Grip::none || (held.empty() && !dragged && event.getDistanceFromDragStart() < 3)) return;
        const auto height = std::clamp(1 - (event.position.y - inset) / (getHeight() - 2 * inset), 0.0f, 1.0f);
        const auto place = std::clamp((event.position.x - inset) / (getWidth() - 2 * inset), 0.0f, 1.0f);
        const auto rising = [&](double from, double to) { return to >= from; };
        const auto bent = [&](bool up) { return std::clamp(start + (up ? 1 : -1) * event.getDistanceFromDragStartY() * 0.8, -100., 100.); };
        if (drawn()) {
            const auto index = grip.kind == Grip::line ? grip.index - 1 : grip.index;
            auto& point = points[index];
            if (grip.kind == Grip::line) point.curve = juce::roundToInt(bent(rising(point.value, points[index + 1].value)));
            else {
                point.value = juce::roundToInt(height * 1000) * 10;
                if (index > 0 && index + 1 < points.size())
                    point.time = std::clamp(juce::roundToInt(place * 1000) * 10, points[index - 1].time, points[index + 1].time);
            }
            dragged = index;
        } else if (grip.kind == Grip::line) {
            const auto id = curve_of(grip.index);
            set(id, std::round(bent(id == "attack-curve")));
        } else {
            const auto stage = [&](std::string_view id, std::size_t room, double from) {
                const auto& descriptor = *std::ranges::find(parameters, id, &ParameterDescriptor::id);
                set(id, std::round(100 * scale_value(descriptor.scale, descriptor.minimum, descriptor.maximum, std::pow(std::clamp((place - from) / rooms[room], 0., 1.), 1 / opening))) / 100);
            };
            const auto list = corners();
            const auto from = [&](std::size_t index) { return static_cast<double>((list[index].at.x - inset) / (getWidth() - 2 * inset)); };
            if (grip.index == 1) stage("attack", 0, from(0));
            if (grip.index == 2) stage("hold", 1, from(1));
            if (grip.index == 3) {
                stage("decay", 2, from(2));
                set("sustain", std::round(height * 1000) / 10);
            }
            if (grip.index == 5) stage("release", 4, from(4));
        }
        if (!held.empty() && preview) preview({held.begin(), held.end()});
        repaint();
    }
    void mouseUp(const juce::MouseEvent&) override {
        const auto changes = std::exchange(held, {});
        const auto point = std::exchange(dragged, {});
        grip = {};
        if (!changes.empty() && commit) commit({changes.begin(), changes.end()});
        if (point && move) move(*point, points[*point]);
    }
    void mouseDoubleClick(const juce::MouseEvent& event) override {
        if (!drawn()) return;
        const auto found = find(event.position);
        if (found.kind == Grip::corner) {
            if (found.index > 0 && found.index + 1 < points.size() && remove) remove(found.index);
        } else if (add && points.size() < max_points) {
            const auto share = [&](float at, int size) { return juce::roundToInt(std::clamp((at - inset) / (static_cast<float>(size) - 2 * inset), 0.0f, 1.0f) * 1000) * 10; };
            add({share(event.position.x, getWidth()), point_scale - share(event.position.y, getHeight()), 0});
        }
    }
    // The editor closes during a drag.
    void abandon() {
        if (!std::exchange(held, {}).empty() && preview) preview({});
    }

    // Where a corner is, for a test that drags it.
    juce::Point<float> corner(std::size_t index) const { return corners().at(index).at; }

private:
    struct Grip {
        enum Kind { none, corner, line } kind{none};
        std::size_t index{}; // Of the corner, or of the one at the end of the line.
        bool operator==(const Grip&) const = default;
    };
    struct Corner { juce::Point<float> at; double curve{}; bool handle{true}; }; // The curve leads here.
    static constexpr float inset = 9;
    static constexpr std::array rooms{.27, .13, .27, .08, .25};
    static constexpr double opening = .6;

    ui::Theme& theme;
    std::span<const ParameterDescriptor> parameters;
    std::map<std::string, double, std::less<>> values;
    std::map<std::string, ParameterValue, std::less<>> held; // Being dragged.
    Points points{starter(Starter::pump)};
    std::optional<std::size_t> dragged;
    Grip hover, grip;
    double start{};
    float level{-1};

    float x(double place) const { return inset + static_cast<float>(place) * (static_cast<float>(getWidth()) - 2 * inset); }
    float y(double height) const { return static_cast<float>(getHeight()) - inset - static_cast<float>(height) * (static_cast<float>(getHeight()) - 2 * inset); }
    double value(std::string_view id) const {
        const auto found = values.find(id);
        return found == values.end() ? 0 : found->second;
    }
    void set(std::string_view id, double next) {
        values.insert_or_assign(std::string(id), next);
        held.insert_or_assign(std::string(id), next);
    }
    bool drawn() const { return value("shape") != 0; }
    static std::string_view curve_of(std::size_t corner) { return corner == 1 ? "attack-curve" : corner == 3 ? "decay-curve" : "release-curve"; }

    std::vector<Corner> corners() const {
        std::vector<Corner> list;
        if (drawn()) {
            for (std::size_t i = 0; i < points.size(); ++i)
                list.push_back({{x(points[i].time / double(point_scale)), y(points[i].value / double(point_scale))}, i ? points[i - 1].curve : 0.});
            return list;
        }
        const auto width = [&](std::string_view id, std::size_t room) {
            const auto& descriptor = *std::ranges::find(parameters, id, &ParameterDescriptor::id);
            return rooms[room] * std::pow(scale_position(descriptor.scale, descriptor.minimum, descriptor.maximum, value(id)), opening);
        };
        const auto sustain = value("sustain") / 100;
        double at = 0;
        list.push_back({{x(0), y(0)}, 0, false});
        list.push_back({{x(at += width("attack", 0)), y(1)}, value("attack-curve")});
        list.push_back({{x(at += width("hold", 1)), y(1)}, 0});
        list.push_back({{x(at += width("decay", 2)), y(sustain)}, value("decay-curve")});
        // A one shot has no time at the sustain level.
        const bool once = value("play") != 0 || value("trigger") == 2;
        list.push_back({{x(at += once ? 0 : rooms[3]), y(sustain)}, 0, false});
        list.push_back({{x(at += width("release", 4)), y(0)}, value("release-curve")});
        return list;
    }
    static juce::Point<float> between(const Corner& from, const Corner& to, double part) {
        return {from.at.x + static_cast<float>(part) * (to.at.x - from.at.x), from.at.y + static_cast<float>(bend(to.curve, part)) * (to.at.y - from.at.y)};
    }
    Grip find(juce::Point<float> at) const {
        const auto list = corners();
        Grip best;
        float nearest = 10;
        for (std::size_t i = 0; i < list.size(); ++i)
            // Of two corners at one place the later comes first, so that a stage of no length can be opened.
            if (const auto distance = list[i].at.getDistanceFrom(at); list[i].handle && distance <= nearest) {
                nearest = distance;
                best = {Grip::corner, i};
            }
        if (best.kind != Grip::none) return best;
        for (std::size_t i = 1; i < list.size(); ++i) {
            if (!drawn() && i != 1 && i != 3 && i != 5) continue;
            const auto wide = list[i].at.x - list[i - 1].at.x;
            if (std::abs(list[i].at.y - list[i - 1].at.y) < 4 || at.x < list[i - 1].at.x || at.x > list[i].at.x || wide < 6) continue;
            for (int part = 0; part <= 32; ++part)
                if (between(list[i - 1], list[i], part / 32.).getDistanceFrom(at) < 8) return {Grip::line, i};
        }
        return {};
    }
};

// The last five seconds: the envelope, its starts, and what a trigger that listens hears.
class EnvelopeHistory final : public juce::Component {
public:
    struct Entry { float envelope{}, key{-100}; bool start{}; };
    explicit EnvelopeHistory(ui::Theme& appearance) : theme(appearance) { setInterceptsMouseClicks(false, false); }

    void add(const Entry& entry) {
        entries[end] = entry;
        end = (end + 1) % entries.size();
        repaint();
    }
    // The level that starts the envelope, or nothing for a trigger that does not listen.
    void listen(std::optional<float> level) {
        if (std::exchange(threshold, level) != level) repaint();
    }
    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        well(g, theme, area);
        const auto foot = area.getBottom() - 10, height = foot - 6;
        const auto y = [&](float share) { return foot - juce::jlimit(0.0f, 1.0f, share) * height; };
        const auto level = [&](float decibels) { return y((decibels + 60) / 60); };
        const auto step = (area.getWidth() - 2) / static_cast<float>(entries.size() - 1);
        juce::Path key, envelope;
        key.startNewSubPath(1, foot);
        g.setColour(theme.colors.focus);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[(end + i) % entries.size()];
            const auto x = 1 + step * static_cast<float>(i);
            key.lineTo(x, level(entry.key));
            if (i) envelope.lineTo(x, y(entry.envelope / 100)); else envelope.startNewSubPath(x, y(entry.envelope / 100));
            if (entry.start) g.fillRect(x - 0.75f, foot + 2, 1.5f, 6.0f);
        }
        key.lineTo(area.getRight() - 1, foot);
        key.closeSubPath();
        if (threshold) {
            g.setColour(theme.colors.muted.withAlpha(0.35f));
            g.fillPath(key);
            constexpr std::array dashes{5.0f, 4.0f};
            g.setColour(theme.colors.ink.withAlpha(0.7f));
            g.drawDashedLine({1, level(*threshold), area.getRight() - 1, level(*threshold)}, dashes.data(), 2);
        }
        g.setColour(theme.colors.accent);
        g.strokePath(envelope, juce::PathStrokeType(1.6f));
        rim(g, theme, area);
    }

private:
    ui::Theme& theme;
    std::array<Entry, 500> entries{};
    std::size_t end{};
    std::optional<float> threshold;
};

} // namespace kj::native::envelope_detail
