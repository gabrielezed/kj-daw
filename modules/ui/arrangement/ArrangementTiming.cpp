#include "Arrangement.hpp"
#include "../inspector/Inspector.hpp"
#include <kj/records.hpp>

namespace kj::ui {
namespace {

auto closest_point(const auto& points, Tick tick) {
    auto next = std::ranges::lower_bound(points, tick, {}, &std::decay_t<decltype(points.front())>::start);
    if (next == points.begin()) return next;
    const auto previous = std::prev(next);
    return next == points.end() || tick.value - previous->start.value < next->start.value - tick.value ? previous : next;
}

template<class Integer>
Integer field_integer(juce::AlertWindow& form, const char* name) {
    Record value(form.getTextEditorContents(name).toStdString());
    const auto result = value.integer<Integer>();
    value.end();
    return result;
}

} // namespace

void Arrangement::paint_timing(juce::Graphics& g, const Palette& p) const {
    const auto width = getWidth() - header_width;
    const auto left = timeline.tick(0);
    const auto right = timeline.tick(width);
    const auto lane = [&](const auto& points, int y, const auto& label) {
        g.setColour(p.panel);
        g.fillRect(0, y, width, timing_height);
        g.setColour(p.line);
        g.drawHorizontalLine(y + timing_height - 1, 0.0f, static_cast<float>(width));
        auto point = std::ranges::lower_bound(points, Tick{left}, {}, &std::decay_t<decltype(points.front())>::start);
        float label_end = -1;
        for (; point != points.end() && point->start.value <= right; ++point) {
            const auto x = timeline.x(point->start.value);
            g.setColour(p.accent);
            g.fillRect(x, static_cast<float>(y + 3), 2.0f, static_cast<float>(timing_height - 6));
            if (x >= label_end) {
                text(g, label(*point), {static_cast<int>(x) + 5, y, 67, timing_height}, p.ink, 11, true);
                label_end = x + 72;
            }
        }
    };
    lane(state.view.project->tempos, ruler_height, [](const TempoPoint& point) {
        return juce::String(point.milli_bpm / 1000.0, point.milli_bpm % 1000 ? 3 : 0);
    });
    lane(state.view.project->meters, ruler_height + timing_height, [](const MeterPoint& point) {
        return juce::String(point.meter.numerator) + "/" + juce::String(point.meter.denominator);
    });
}

void Arrangement::paint_ruler_markers(juce::Graphics& g, const Palette& p) const {
    // Tempo and meter changes after the start are flagged in the ruler, as in a console DAW.
    const auto width = getWidth() - header_width;
    const auto right = timeline.tick(width);
    struct Flag { std::int64_t tick; juce::String label; };
    std::vector<Flag> flags;
    for (const auto& point : state.view.project->tempos)
        if (point.start.value > 0 && point.start.value <= right)
            flags.push_back({point.start.value, juce::String(point.milli_bpm / 1000.0, point.milli_bpm % 1000 ? 2 : 0) + " BPM"});
    for (const auto& point : state.view.project->meters)
        if (point.start.value > 0 && point.start.value <= right)
            flags.push_back({point.start.value, juce::String(point.meter.numerator) + "/" + juce::String(point.meter.denominator)});
    std::ranges::stable_sort(flags, {}, &Flag::tick);
    for (std::size_t i = 0; i < flags.size(); ++i) {
        const auto x = static_cast<int>(timeline.x(flags[i].tick));
        if (x < -80 || x > width) continue;
        auto label = flags[i].label;
        while (i + 1 < flags.size() && flags[i + 1].tick == flags[i].tick) label += "  " + flags[++i].label;
        const auto box = juce::Rectangle<int>(x, ruler_height - 12, 12 + static_cast<int>(label.length()) * 6, 11);
        g.setColour(p.panel);
        g.fillRect(box);
        g.setColour(p.accent);
        g.fillRect(x, ruler_height - 13, 2, 13);
        text(g, label, box.withTrimmedLeft(4), p.accent, 10, true);
    }
}

std::pair<Tick, std::uint64_t> Arrangement::timing_target(bool tempo, int pixel) const {
    const auto& project = *state.view.project;
    const Tick tick{std::max<std::int64_t>(0, timeline.tick(pixel))};
    const auto hit = [&](const auto& points) {
        const auto point = closest_point(points, tick);
        return std::abs(timeline.x(point->start.value) - static_cast<float>(pixel)) <= 8.0f ?
            std::pair{point->start, point->id.value} : std::pair{tick, std::uint64_t{}};
    };
    auto [start, id] = tempo ? hit(project.tempos) : hit(project.meters);
    if (id == 0) {
        start = tempo ? Tick{snapped(start.value)} : state.meter().snap_bar(start);
        if (tempo) {
            const auto point = closest_point(project.tempos, start);
            if (point->start == start) id = point->id.value;
        } else {
            const auto point = closest_point(project.meters, start);
            if (point->start == start) id = point->id.value;
        }
    }
    return {start, id};
}

void Arrangement::ruler_menu(const juce::MouseEvent& event) {
    const auto pixel = event.x - header_width;
    const auto [tempo_start, tempo_id] = timing_target(true, pixel);
    const auto [meter_start, meter_id] = timing_target(false, pixel);
    juce::PopupMenu menu;
    menu.addItem(1, tempo_id ? (tempo_start.value ? "Edit Tempo Change..." : "Edit Initial Tempo...") : "Insert Tempo Change Here...");
    if (tempo_id && tempo_start.value) menu.addItem(2, "Delete Tempo Change");
    menu.addSeparator();
    menu.addItem(3, meter_id ? (meter_start.value ? "Edit Time Signature Change..." : "Edit Initial Time Signature...")
                             : "Insert Time Signature Change at This Bar...");
    if (meter_id && meter_start.value) menu.addItem(4, "Delete Time Signature Change");
    const auto base = state.view.revision;
    const auto generation = state.generation;
    const auto screen = event.getScreenPosition();
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({screen.x, screen.y, 1, 1}),
        [safe = SafePointer<Arrangement>(this), tempo_start, tempo_id, meter_start, meter_id, base, generation](int choice) {
            if (!safe || !choice || safe->state.generation != generation) return;
            if (choice == 1) safe->timing_dialog(true, tempo_start, tempo_id, base, generation);
            else if (choice == 3) safe->timing_dialog(false, meter_start, meter_id, base, generation);
            else safe->perform([&] {
                const std::array commands{choice == 2 ? Command{RemoveTempoPoint{{tempo_id}}} : Command{RemoveMeterPoint{{meter_id}}}};
                safe->state.commit(commands, base);
            });
        });
}

void Arrangement::ruler_edit(const juce::MouseEvent& event) {
    const auto pixel = event.x - header_width;
    const auto [tempo_start, tempo_id] = timing_target(true, pixel);
    const auto [meter_start, meter_id] = timing_target(false, pixel);
    if (tempo_id && tempo_start.value) timing_dialog(true, tempo_start, tempo_id, state.view.revision, state.generation);
    else if (meter_id && meter_start.value) timing_dialog(false, meter_start, meter_id, state.view.revision, state.generation);
}

void Arrangement::timing_mouse(const juce::MouseEvent& event) {
    const bool tempo = event.y < ruler_height + timing_height;
    const auto [start, id] = timing_target(tempo, event.x - header_width);
    if (event.mods.isPopupMenu()) timing_menu(tempo, start, id, event.getScreenPosition());
    else if (event.getNumberOfClicks() > 1)
        timing_dialog(tempo, start, id, state.view.revision, state.generation);
}

void Arrangement::timing_at_playhead(bool tempo) {
    const Tick start = tempo ? playhead : state.meter().snap_bar(playhead);
    const auto& project = *state.view.project;
    const auto id_at = [start](const auto& points) {
        const auto point = closest_point(points, start);
        return point->start == start ? point->id.value : std::uint64_t{};
    };
    timing_menu(tempo, start, tempo ? id_at(project.tempos) : id_at(project.meters),
                localPointToGlobal(juce::Point<int>{header_width + 16, ruler_height + (tempo ? 0 : timing_height)}));
}

void Arrangement::timing_menu(bool tempo, Tick start, std::uint64_t id, juce::Point<int> screen) {
    juce::PopupMenu menu;
    menu.addItem(1, id == 0 ? (tempo ? "Add Tempo Change..." : "Add Time Signature Change...") :
                            (start.value == 0 ? "Edit Initial Change..." : "Edit or Move Change..."));
    if (id != 0 && start.value != 0) menu.addItem(2, "Delete Change");
    const auto base = state.view.revision;
    const auto generation = state.generation;
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({screen.x, screen.y, 1, 1}),
        [safe = SafePointer<Arrangement>(this), tempo, start, id, base, generation](int choice) {
            if (!safe || !choice || safe->state.generation != generation) return;
            if (choice == 1) safe->timing_dialog(tempo, start, id, base, generation);
            else safe->perform([&] {
                const std::array commands{tempo ? Command{RemoveTempoPoint{{id}}} : Command{RemoveMeterPoint{{id}}}};
                safe->state.commit(commands, base);
            });
        });
}

void Arrangement::timing_dialog(bool tempo, Tick start, std::uint64_t id, Revision base, std::uint64_t generation) {
    if (state.view.revision != base) {
        if (report) report("Working revision changed. Open the timing point again.");
        return;
    }
    const auto editable_tick = start.value != 0 || id == 0;
    auto form = std::make_unique<juce::AlertWindow>(
        tempo ? "Tempo Change" : "Time Signature Change",
        tempo ? "Enter the BPM and project tick." : "Time signature changes start on a bar boundary.", juce::MessageBoxIconType::NoIcon, this);
    if (editable_tick) form->addTextEditor("tick", juce::String(start.value), "Project tick");
    if (tempo) {
        const auto bpm = state.elapsed().tempo_at(start);
        form->addTextEditor("bpm", juce::String(bpm / 1000.0, 3), "BPM");
    } else {
        const auto meter = state.meter().position(start).meter;
        form->addTextEditor("numerator", juce::String(meter.numerator), "Beats per bar");
        form->addTextEditor("denominator", juce::String(meter.denominator), "Beat denominator");
    }
    form->addButton("Apply", 1, juce::KeyPress(juce::KeyPress::returnKey));
    form->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    form->setColour(juce::AlertWindow::backgroundColourId, theme.colors.panel);
    form->setColour(juce::AlertWindow::textColourId, theme.colors.ink);
    form->setColour(juce::AlertWindow::outlineColourId, theme.colors.line);
    auto* window = form.release();
    window->centreAroundComponent(this, window->getWidth(), window->getHeight());
    window->enterModalState(true, juce::ModalCallbackFunction::create(
        [safe = SafePointer<Arrangement>(this), window, tempo, id, base, generation, editable_tick](int choice) {
            if (!safe || safe->state.generation != generation) return;
            if (choice == 1) safe->perform([&] {
                const Tick position{editable_tick ? field_integer<std::int64_t>(*window, "tick") : 0};
                std::vector<Command> commands;
                if (tempo) {
                    const auto bpm = Inspector::parse(window->getTextEditorContents("bpm"));
                    if (!bpm || *bpm < min_tempo / 1000.0 || *bpm > max_tempo / 1000.0)
                        throw Error(ErrorCode::invalid, "Enter a tempo between 10 and 999 BPM.");
                    const auto milli = static_cast<unsigned>(std::lround(*bpm * 1000));
                    if (!id) commands.emplace_back(AddTempoPoint{position, milli});
                    else {
                        commands.emplace_back(EditTempoPoint{{id}, milli});
                        commands.emplace_back(MoveTempoPoint{{id}, position});
                    }
                } else {
                    const Meter meter{field_integer<unsigned>(*window, "numerator"),
                                      field_integer<unsigned>(*window, "denominator")};
                    if (!id) commands.emplace_back(AddMeterPoint{position, meter});
                    else {
                        commands.emplace_back(EditMeterPoint{{id}, meter});
                        commands.emplace_back(MoveMeterPoint{{id}, position});
                    }
                }
                safe->state.commit(commands, base);
            });
            safe->grabKeyboardFocus();
        }), true);
}

} // namespace kj::ui
