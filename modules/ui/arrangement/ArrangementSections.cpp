#include "Arrangement.hpp"
#include <kj/records.hpp>

// TIME-003 (ADR-052): the SECTIONS lane shows markers and edits them through the markers.* operations.
namespace kj::ui {
namespace {

Tick field_tick(juce::AlertWindow& form, const char* name) {
    Record value(form.getTextEditorContents(name).trim().toStdString());
    const Tick result{value.integer<std::int64_t>()};
    value.end();
    return result;
}

juce::String label_of(const Marker& marker) { return juce::String::fromUTF8(marker.name.c_str()); }

} // namespace

void Arrangement::paint_sections(juce::Graphics& g, const Palette& palette) const {
    const auto y = conductor_bottom();
    const auto width = getWidth() - header_width;
    g.setColour(palette.line);
    g.drawHorizontalLine(y + timing_height - 1, 0.0f, static_cast<float>(width));
    for (const auto& marker : state.view.project->markers) {
        const bool dragged = marker_drag && marker_drag->id == marker.id;
        const auto start = dragged ? marker_drag->start.value : marker.start.value;
        const auto length = dragged ? marker_drag->length.value : marker.length.value;
        const auto left = timeline.x(start), right = timeline.x(start + length);
        const auto label = label_of(marker);
        const auto colour = track_colour(marker.id.value);
        if (length == 0) {
            if (left < -200.0f || left > static_cast<float>(width)) continue;
            g.setColour(colour);
            g.fillRect(left, static_cast<float>(y + 3), 2.0f, static_cast<float>(timing_height - 6));
            text(g, label, {static_cast<int>(left) + 5, y, 180, timing_height}, palette.ink, 11, true);
            continue;
        }
        if (right < 0.0f || left > static_cast<float>(width)) continue;
        const juce::Rectangle<float> area{left, static_cast<float>(y + 2), std::max(3.0f, right - left - 1.0f),
                                         static_cast<float>(timing_height - 5)};
        g.setColour(colour.withAlpha(dragged ? 0.7f : 0.34f));
        g.fillRoundedRectangle(area, 3.0f);
        g.setColour(dragged ? palette.focus : colour);
        g.drawRoundedRectangle(area.reduced(0.5f), 3.0f, 1.0f);
        // Keep the name readable while the start of a long section is scrolled out of view.
        const auto from = std::max(0.0f, left);
        auto until = area.getRight();
        const auto place = place_of(marker);
        const auto hover = variant_hover && variant_hover->place == place ? variant_hover : std::nullopt;
        if (const auto choices = section_switch(marker)) {
            const bool original = hearing_original && hearing_original->place == place;
            VariantSwitch::paint(g, palette, choices->translated(-header_width, 0),
                                 variant_label(section_choice(*state.view.project, place), choices->getWidth() - 2 * VariantSwitch::arrow, original),
                                 original ? VariantSwitch::Part::name : hover ? hover->part : VariantSwitch::Part::none, 1.0f);
            until = static_cast<float>(choices->getX() - header_width);
        } else if (const auto plus = section_plus(marker)) {
            VariantSwitch::paint_plus(g, palette, plus->translated(-header_width, 0), hover && hover->plus);
            until = static_cast<float>(plus->getX() - header_width);
        }
        text(g, label, juce::Rectangle<float>(from, area.getY(), std::max(0.0f, until - from), area.getHeight())
                           .toNearestInt().reduced(6, 0), palette.ink, 11, true);
    }
}

const Marker* Arrangement::hit_marker(int x) const {
    const auto pixel = static_cast<float>(x - header_width);
    const auto& markers = state.view.project->markers;
    for (auto marker = markers.rbegin(); marker != markers.rend(); ++marker) {
        const auto left = timeline.x(marker->start.value);
        const auto right = marker->length.value ? timeline.x(marker->start.value + marker->length.value) : left + 60.0f;
        if (pixel >= left - (marker->length.value ? 0.0f : 3.0f) && pixel < std::max(left + 3.0f, right)) return &*marker;
    }
    return nullptr;
}

std::pair<Tick, Tick> Arrangement::new_section_range(Tick at) const {
    if (time_selection)
        return {time_selection->first, {time_selection->second.value - time_selection->first.value}};
    return {at, {std::min(state.meter().position(at).meter.bar_ticks(), max_tick - at.value)}};
}

void Arrangement::section_at_playhead() {
    const auto [start, length] = new_section_range(state.meter().snap_bar(playhead));
    section_dialog(std::nullopt, start, length);
}

void Arrangement::section_mouse(const juce::MouseEvent& event) {
    const auto at = clamp_tick(snapped(timeline.tick(event.x - header_width)));
    const auto* hit = hit_marker(event.x);
    if (event.mods.isPopupMenu()) {
        section_menu(hit ? std::optional(*hit) : std::nullopt, {at}, event.getScreenPosition());
        return;
    }
    if (!hit) {
        if (event.getNumberOfClicks() > 1)
            section_dialog(std::nullopt, {at}, {std::min(state.meter().position({at}).meter.bar_ticks(), max_tick - at)});
        else if (seek) seek({at});
        return;
    }
    const auto marker = *hit;
    if (event.getNumberOfClicks() > 1) {
        section_dialog(marker, marker.start, marker.length);
        return;
    }
    // One click moves the play cursor and selects the time range, so the section can be heard or exported.
    if (marker.length.value) set_time_selection(marker.start.value, marker.start.value + marker.length.value);
    if (marker.length.value) {
        choose_place(place_of(marker));
        if (place_changed) place_changed();
    }
    if (seek) seek(marker.start);
    const auto right = timeline.x(marker.start.value + marker.length.value);
    const bool resize = marker.length.value && std::abs(static_cast<float>(event.x - header_width) - right) <= 6.0f;
    marker_drag = MarkerDrag{state.view.revision, state.generation, marker.id, marker.start, marker.length,
                             marker.start, marker.length, event.x, resize};
}

void Arrangement::section_drag(const juce::MouseEvent& event) {
    auto& current = *marker_drag;
    if (current.generation != state.generation || current.base != state.view.revision) { cancel(); return; }
    // A small movement during a click must not edit the section.
    if (current.start == current.from && current.length == current.span && std::abs(event.x - current.x) < 4) return;
    const auto delta = std::llround((event.x - current.x) / timeline.pixels_per_tick());
    const auto place = [&](std::int64_t tick) { return event.mods.isAltDown() ? clamp_tick(tick) : snapped(tick); };
    if (current.resize)
        current.length = {std::clamp(place(current.from.value + current.span.value + delta) - current.from.value,
                                     std::int64_t{1}, max_tick - current.from.value)};
    else current.start = {std::clamp(place(current.from.value + delta), std::int64_t{}, max_tick - current.span.value)};
    repaint();
}

void Arrangement::section_release() {
    const auto current = *marker_drag;
    cancel();
    if (current.generation != state.generation || (current.start == current.from && current.length == current.span)) return;
    perform([&] {
        const std::array<Command, 1> commands{current.resize ? Command{ResizeMarker{current.id, current.length}}
                                                             : Command{MoveMarker{current.id, current.start}}};
        state.commit(commands, current.base);
        if (current.length.value) set_time_selection(current.start.value, current.start.value + current.length.value);
    });
}

void Arrangement::section_menu(std::optional<Marker> marker, Tick at, juce::Point<int> screen) {
    juce::PopupMenu menu;
    if (marker) {
        menu.addItem(1, "Edit " + label_of(*marker) + "...");
        menu.addItem(2, "Remove " + label_of(*marker));
        if (marker->length.value) menu.addSubMenu("Variants", variant_menu(place_of(*marker)));
        menu.addSeparator();
    }
    menu.addItem(3, "Add section here...");
    menu.addItem(4, "Add section from time selection...", time_selection.has_value());
    menu.addItem(5, "Add marker here...");
    const auto base = state.view.revision;
    const auto generation = state.generation;
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({screen.x, screen.y, 1, 1}),
        [safe = SafePointer<Arrangement>(this), marker, at, base, generation](int choice) {
            if (!safe || choice <= 0 || // The items of the variants act by themselves.
                 safe->state.generation != generation) return;
            if (choice == 1) safe->section_dialog(marker, marker->start, marker->length);
            else if (choice == 2) safe->perform([&] {
                const std::array<Command, 1> commands{RemoveMarker{marker->id}};
                safe->state.commit(commands, base);
            });
            else if (choice == 4) {
                const auto [start, length] = safe->new_section_range(at);
                safe->section_dialog(std::nullopt, start, length);
            } else {
                const auto measure = safe->state.meter().position(at).meter.bar_ticks();
                safe->section_dialog(std::nullopt, at, {choice == 5 ? 0 : std::min(measure, max_tick - at.value)});
            }
        });
}

void Arrangement::section_dialog(std::optional<Marker> marker, Tick start, Tick length) {
    if (marker && std::ranges::find(state.view.project->markers, *marker) == state.view.project->markers.end()) {
        if (report) report("The section changed. Open it again.");
        return;
    }
    const auto base = state.view.revision;
    const auto generation = state.generation;
    auto form = std::make_unique<juce::AlertWindow>(marker ? "Edit Section" : "Add Section",
        "Length 0 makes a point marker. Agents render and analyze a section by its name.",
        juce::MessageBoxIconType::NoIcon, this);
    form->addTextEditor("name", marker ? label_of(*marker)
                                      : "Section " + juce::String(state.view.project->markers.size() + 1), "Name");
    form->addTextEditor("start", juce::String(start.value), "Start tick");
    form->addTextEditor("length", juce::String(length.value), "Length in ticks");
    form->addButton(marker ? "Apply" : "Add", 1, juce::KeyPress(juce::KeyPress::returnKey));
    form->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    form->setColour(juce::AlertWindow::backgroundColourId, theme.colors.panel);
    form->setColour(juce::AlertWindow::textColourId, theme.colors.ink);
    form->setColour(juce::AlertWindow::outlineColourId, theme.colors.line);
    auto* window = form.release();
    window->centreAroundComponent(this, window->getWidth(), window->getHeight());
    window->enterModalState(true, juce::ModalCallbackFunction::create(
        [safe = SafePointer<Arrangement>(this), window, marker, base, generation](int choice) {
            if (!safe || safe->state.generation != generation) return;
            if (choice == 1) safe->perform([&] {
                const auto name = window->getTextEditorContents("name").trim().toStdString();
                const auto from = field_tick(*window, "start"), span = field_tick(*window, "length");
                std::vector<Command> commands;
                if (!marker) commands.emplace_back(AddMarker{name, from, span});
                else {
                    // Shorten first so that a later start never leaves the timeline halfway.
                    commands.emplace_back(ResizeMarker{marker->id, {std::min(span.value, marker->length.value)}});
                    commands.emplace_back(MoveMarker{marker->id, from});
                    commands.emplace_back(ResizeMarker{marker->id, span});
                    commands.emplace_back(RenameMarker{marker->id, name});
                }
                safe->state.commit(commands, base);
            });
            safe->grabKeyboardFocus();
        }), true);
    if (auto* name = window->getTextEditor("name")) name->grabKeyboardFocus();
}

} // namespace kj::ui
