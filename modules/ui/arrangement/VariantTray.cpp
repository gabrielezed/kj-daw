#include "VariantTray.hpp"

namespace kj::ui {
namespace {

VariantChoice offered(const Project& project, const VariantPlace& place) {
    const bool whole = !place.section() && !place.start.value && !place.length.value;
    if (whole)
        if (auto choice = track_choice(project, place.tracks.front()); choice.several()) return choice;
    return choice_at(project, place);
}

} // namespace

VariantTray::Card::Card(VariantTray& owner, VariantId id) : variant(id), tray(owner) {
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    for (auto* button : {&compare, &rename, &away}) {
        button->setWantsKeyboardFocus(false);
        button->setMouseClickGrabsKeyboardFocus(false);
        button->setMouseCursor(juce::MouseCursor::NormalCursor);
        addChildComponent(button);
    }
    compare.setTooltip("Renders what plays now and this version, then lets you change between them at equal loudness");
    away.setTooltip("Hides this version and keeps it. Put Away at the top brings it back");
    compare.onClick = [this] { tray.run([this] { tray.arrangement.compare_with(*tray.shown, variant); }); };
    rename.onClick = [this] { tray.run([this] { tray.arrangement.rename_variant(variant); }); };
    away.onClick = [this] { tray.run([this] { tray.arrangement.put_away(*tray.shown, variant); }); };
}

juce::PopupMenu VariantTray::Card::colours() const {
    juce::PopupMenu menu;
    const auto now = std::ranges::find(tray.state.view.project->part_variants, variant, &PartVariant::id);
    if (now == tray.state.view.project->part_variants.end()) return menu;
    for (std::size_t i = 0; i < ItemProperties::colours.size(); ++i) {
        const auto value = ItemProperties::colours[i];
        juce::PopupMenu::Item item(i ? "Colour " + juce::String(static_cast<int>(i)) : juce::String("KJ Colour"));
        item.isTicked = now->colour == value;
        item.colour = i ? juce::Colour(0xff000000u | value) : tray.theme.colors.accent;
        item.action = [safe = juce::Component::SafePointer<VariantTray>(&tray), id = variant, value] {
            if (safe) safe->run([&] { safe->state.commit({SetVariantColour{id, value}}); });
        };
        menu.addItem(std::move(item));
    }
    return menu;
}

void VariantTray::Card::paint(juce::Graphics& g) {
    const auto& p = tray.theme.colors;
    const auto body = getLocalBounds().toFloat().reduced(1.0f);
    g.setColour(playing ? p.panel.interpolatedWith(p.accent, 0.12f) : p.panel.interpolatedWith(p.ink, over ? 0.12f : 0.05f));
    g.fillRoundedRectangle(body, 4.0f);
    g.setColour(colour);
    g.fillRoundedRectangle(body.withWidth(5.0f), 2.0f);
    g.setColour(playing ? p.accent : p.line);
    g.drawRoundedRectangle(body, 4.0f, playing ? 1.5f : 1.0f);

    auto area = getLocalBounds().withTrimmedLeft(12).reduced(4, 4);
    auto top = area.removeFromTop(17);
    const auto lamp = top.removeFromLeft(14).toFloat().withSizeKeepingCentre(7.0f, 7.0f);
    if (heard) {
        g.setColour(p.accent.withAlpha(0.3f));
        g.fillEllipse(lamp.expanded(3.0f));
    }
    g.setColour(heard ? p.accent.brighter(0.3f) : p.backdrop);
    g.fillEllipse(lamp);
    text(g, name, top.withTrimmedLeft(4), p.ink, 12, true);
    text(g, words, area.removeFromBottom(over ? 36 : 17).removeFromTop(16), p.muted, 11);

    const auto picture = area.reduced(0, 2).toFloat();
    g.setColour(p.well);
    g.fillRoundedRectangle(picture, 2.0f);
    if (tray.rows.empty()) return;
    const auto room = picture.reduced(2.0f);
    const auto lane = room.getHeight() / static_cast<float>(tray.rows.size());
    const auto x = [&](std::int64_t tick) {
        const auto share = static_cast<double>(std::clamp(tick, tray.from, tray.to) - tray.from) / static_cast<double>(tray.to - tray.from);
        return room.getX() + static_cast<float>(share) * room.getWidth();
    };
    for (std::size_t i = 0; i < tray.rows.size(); ++i) {
        const auto& row = tray.rows[i];
        const auto y = room.getY() + lane * static_cast<float>(i);
        const auto tint = track_colour(row.track.value);
        g.setColour(tint.withAlpha(0.55f));
        for (const auto& item : music.items)
            if (item.track == row.track)
                g.fillRect(juce::Rectangle<float>(x(item.item.start.value), y + 0.5f, std::max(1.5f, x(item.end.value) - x(item.item.start.value) - 1.0f), std::max(1.0f, lane - 1.0f)));
        g.setColour(tint.brighter(0.25f));
        const auto step = std::clamp(lane / static_cast<float>(row.highest - row.lowest + 1), 0.5f, 3.0f);
        const auto thick = std::max(1.2f, step);
        for (const auto& note : music.notes) {
            if (note.track != row.track) continue;
            const auto level = row.highest == row.lowest ? 0.5f : static_cast<float>(row.highest - note.pitch) / static_cast<float>(row.highest - row.lowest);
            const auto start = x(note.start.value);
            g.fillRect(juce::Rectangle<float>(start, y + level * std::max(0.0f, lane - thick), std::max(1.2f, x(note.start.value + note.duration.value) - start - 0.5f), thick));
        }
    }
}

// The buttons come up over the card that is pointed at, so that five cards stay calm.
void VariantTray::Card::resized() {
    auto row = getLocalBounds().withTrimmedLeft(14).reduced(3, 4).removeFromBottom(19);
    std::vector<juce::TextButton*> wanted;
    if (!playing) wanted.push_back(&compare);
    if (variant.value) wanted.insert(wanted.end(), {&rename, &away});
    for (auto* button : {&compare, &rename, &away}) button->setVisible(over && std::ranges::find(wanted, button) != wanted.end());
    if (wanted.empty()) return;
    const auto width = row.getWidth() / 3;
    for (auto* button : wanted) button->setBounds(row.removeFromLeft(width).reduced(1, 0));
}

void VariantTray::Card::mouseMove(const juce::MouseEvent&) {
    if (std::exchange(over, true)) return;
    resized();
    repaint();
}

void VariantTray::Card::mouseExit(const juce::MouseEvent&) {
    if (isMouseOver(true)) return; // On one of its buttons.
    over = false;
    resized();
    repaint();
}

void VariantTray::Card::mouseUp(const juce::MouseEvent& e) {
    if (!getLocalBounds().contains(e.getPosition()) || e.mouseWasDraggedSinceMouseDown()) return;
    if (variant.value && strip().contains(e.getPosition()))
        return colours().showMenuAsync(juce::PopupMenu::Options().withDeletionCheck(tray).withTargetComponent(this));
    if (!playing) tray.run([this] { tray.arrangement.choose_variant(*tray.shown, variant); });
}

std::unique_ptr<juce::AccessibilityHandler> VariantTray::Card::createAccessibilityHandler() {
    return std::make_unique<juce::AccessibilityHandler>(*this, juce::AccessibilityRole::radioButton,
        juce::AccessibilityActions().addAction(juce::AccessibilityActionType::press, [this] {
            if (!playing) tray.run([this] { tray.arrangement.choose_variant(*tray.shown, variant); });
        }));
}

VariantTray::VariantTray(Arrangement& lanes, WorkspaceState& workspace, Theme& appearance)
    : arrangement(lanes), state(workspace), theme(appearance), part(theme, "PART", "The versions of this part of the track"),
      track(theme, "TRACK", "The versions of the whole track"), section(theme, "SECTION", "The versions of the section here, on every track"), shut(theme) {
    setTitle("Versions");
    for (const auto& [button, scope] : {std::pair{&part, Scope::part}, {&track, Scope::track}, {&section, Scope::section}})
        button->onClick = [this, scope] {
            const auto wanted = place_in(scope);
            if (!wanted) return;
            arrangement.choose_place(*wanted);
            show(*wanted);
        };
    fresh.setTooltip("Keeps what plays here and goes on with an equal copy  (V)");
    fresh.onClick = [this] { run([this] { arrangement.try_variant(*shown); }); };
    stored.onClick = [this] {
        if (shown) arrangement.away_menu(*shown).showMenuAsync(juce::PopupMenu::Options().withDeletionCheck(*this).withTargetComponent(&stored));
    };
    shut.setTooltip("Close the versions. A click on a name opens them again");
    shut.onClick = [this] { if (close) close(); };
    for (juce::Component* each : std::array<juce::Component*, 6>{&part, &track, &section, &fresh, &stored, &shut}) {
        each->setWantsKeyboardFocus(false); // T, V and Space keep working after a click.
        each->setMouseClickGrabsKeyboardFocus(false);
        addAndMakeVisible(each);
    }
    view.setViewedComponent(&strip, false);
    view.setScrollBarsShown(false, true);
    view.setScrollBarThickness(7);
    addAndMakeVisible(view);
}

void VariantTray::run(const std::function<void()>& action) {
    if (!shown) return;
    try { action(); } catch (const std::exception& e) { if (arrangement.report) arrangement.report(error_text(e)); }
}

void VariantTray::show(const VariantPlace& place) {
    shown = place;
    project.reset();
    refresh();
}

std::optional<VariantPlace> VariantTray::place_in(Scope scope) const {
    if (!shown) return {};
    const auto& music = *state.view.project;
    const auto here = shown->section() ? state.selection.track : shown->tracks.front();
    // The whole time line has no place of its own, so the playhead says which part of it is meant.
    const auto at = shown->start.value || shown->length.value ? shown->start : arrangement.playhead;
    if (scope == Scope::section) {
        if (shown->section()) return shown;
        for (const auto& marker : music.markers)
            if (marker.length.value && marker.start <= at && at.value < marker.start.value + marker.length.value) return ui::place_of(marker);
        return {};
    }
    if (here == pattern_row ? scope == Scope::track || shown->section() : std::ranges::find(music.tracks, here, &Track::id) == music.tracks.end()) return {};
    if (scope == Scope::track) return whole_track(here);
    for (const auto& each : music.parts)
        if (each.track == here && each.start <= at && at < each.end() && each.length.value < max_tick) return ui::place_of(each);
    return {};
}

juce::String VariantTray::heading() const {
    if (!shown) return {};
    const auto& music = *state.view.project;
    if (shown->section()) {
        const auto marker = std::ranges::find_if(music.markers, [&](const Marker& each) { return each.length.value && ui::place_of(each) == *shown; });
        return marker == music.markers.end() ? juce::String("Every track") : juce::String::fromUTF8(marker->name.c_str());
    }
    if (shown->tracks.size() > 1) return juce::String(static_cast<int>(shown->tracks.size())) + " tracks";
    if (shown->tracks.front() == pattern_row) return "Patterns";
    const auto found = std::ranges::find(music.tracks, shown->tracks.front(), &Track::id);
    return found == music.tracks.end() ? juce::String() : juce::String::fromUTF8(found->name.c_str());
}

// Makes the cards from the project. Everything a card shows comes from the versions themselves.
void VariantTray::read() {
    const auto& music = *project;
    const auto choice = offered(music, *shown);
    std::vector<const Part*> parts;
    for (const auto& each : music.parts)
        if (shown->covers(each)) parts.push_back(&each);
    const auto collect = [&](VariantId id) {
        PlayedMusic played;
        for (const auto* each : parts) collect_music(music, each->track, content_of(music, *each, id), shown->start, {shown->end()}, played);
        return played;
    };
    if (!std::ranges::equal(cards, choice.offered, {}, [](const auto& card) { return card->variant; })) {
        // One of them may be handling the click that brought us here.
        for (auto& card : cards) {
            strip.removeChildComponent(card.get());
            juce::MessageManager::callAsync([gone = std::shared_ptr<Card>(std::move(card))] {});
        }
        cards.clear();
        for (const auto id : choice.offered) strip.addAndMakeVisible(*cards.emplace_back(std::make_unique<Card>(*this, id)));
    }
    const auto original = collect({});
    from = shown->start.value;
    to = shown->length.value ? shown->end() : from + 1;
    std::map<TrackId, Row> found;
    for (auto& card : cards) {
        card->music = card->variant.value ? collect(card->variant) : original;
        card->name = juce::String::fromUTF8(variant_name(music, card->variant).c_str());
        card->playing = choice.active == card->variant;
        const auto words = card->variant.value ? in_words(music_difference(original, card->music)) : std::string();
        card->words = !card->variant.value ? juce::String("Where it started") : words.empty() ? juce::String("Same as Original") : juce::String::fromUTF8(words.c_str());
        const auto variant = std::ranges::find(music.part_variants, card->variant, &PartVariant::id);
        card->colour = variant == music.part_variants.end() ? theme.colors.muted : variant->colour ? juce::Colour(0xff000000u | variant->colour) : theme.colors.accent;
        card->setTitle(card->name + (card->playing ? ", playing" : "") + ". " + card->words);
        card->setTooltip(card->words + (card->playing ? "" : ". Click to play this version"));
        for (const auto& note : card->music.notes) {
            auto& row = found.try_emplace(note.track, Row{note.track}).first->second;
            row.lowest = std::min(row.lowest, note.pitch);
            row.highest = std::max(row.highest, note.pitch);
            if (!shown->length.value) to = std::max(to, note.start.value + note.duration.value);
        }
        for (const auto& item : card->music.items) {
            found.try_emplace(item.track, Row{item.track, 0, 0});
            if (!shown->length.value) to = std::max(to, item.end.value);
        }
    }
    rows.clear();
    for (const auto& each : music.tracks) // In the order of the arrangement.
        if (const auto row = found.find(each.id); row != found.end()) rows.push_back(row->second);
    stored.setButtonText("Put Away (" + juce::String(static_cast<int>(choice.away.size())) + ")");
    stored.setVisible(!choice.away.empty());
}

void VariantTray::refresh() {
    if (!shown) return;
    if (project != state.view.project) {
        project = state.view.project;
        read();
    }
    for (const auto& [button, scope] : {std::pair{&part, Scope::part}, {&track, Scope::track}, {&section, Scope::section}}) {
        const auto place = place_in(scope);
        button->setEnabled(place.has_value());
        button->setToggleState(place == shown, juce::dontSendNotification);
    }
    const bool original = arrangement.hearing_original && arrangement.hearing_original->place == *shown;
    for (auto& card : cards) card->heard = original ? !card->variant.value : card->playing;
    resized();
    repaint();
}

void VariantTray::paint(juce::Graphics& g) {
    const auto& p = theme.colors;
    g.fillAll(p.panel);
    g.setColour(p.line);
    g.fillRect(0, 0, getWidth(), 1);
    text(g, "VERSIONS", {10, 5, 70, 22}, p.muted, 11, true);
    text(g, heading(), {80, 5, std::max(0, part.getX() - 86), 22}, p.ink, 12, true);
    if (cards.empty()) text(g, "One version here. New Variant keeps it and goes on with an equal copy.", {12, 40, getWidth() - 24, 40}, p.muted, 12);
}

void VariantTray::resized() {
    auto area = getLocalBounds().reduced(6, 0);
    auto top = area.removeFromTop(30).withTrimmedTop(4).withHeight(24);
    shut.setBounds(top.removeFromRight(CloseButton::size));
    top.removeFromRight(6);
    fresh.setBounds(top.removeFromRight(96).reduced(0, 1));
    top.removeFromRight(4);
    if (stored.isVisible()) stored.setBounds(top.removeFromRight(100).reduced(0, 1));
    top.removeFromLeft(std::clamp(top.getWidth() - 236, 74, 250));
    for (auto* button : {&part, &track, &section}) button->setBounds(top.removeFromLeft(button == &section ? 84 : 70).reduced(2, 1));
    view.setBounds(area.withTrimmedBottom(3));
    // The cards share the room, down to the width where their words can be read. Then the row scrolls.
    const auto count = static_cast<int>(cards.size());
    const auto width = count ? std::clamp(view.getWidth() / count, card_width, 300) : 0;
    const bool scrolls = width * count > view.getWidth();
    strip.setBounds(strip.getX(), 0, width * count, view.getHeight() - (scrolls ? 8 : 0));
    for (int i = 0; i < count; ++i) {
        cards[static_cast<std::size_t>(i)]->setBounds(i * width, 0, width - 6, strip.getHeight());
        cards[static_cast<std::size_t>(i)]->resized();
    }
}

void VariantTray::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
    const auto by = static_cast<int>(200.0f * (std::abs(wheel.deltaX) > std::abs(wheel.deltaY) ? wheel.deltaX : wheel.deltaY));
    if (strip.getWidth() > view.getWidth()) view.setViewPosition(std::max(0, view.getViewPositionX() - by), 0);
    else Component::mouseWheelMove(e, wheel);
}

} // namespace kj::ui
