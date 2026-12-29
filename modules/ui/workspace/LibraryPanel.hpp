#pragma once

#include "../components/LampButton.hpp"
#include "../core/Text.hpp"
#include "../inspector/DeviceControl.hpp"

#include <kj/sample_library.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

namespace kj::ui {

// The sounds that the musician keeps outside the project (ADR-115), found by name and by tag (ADR-116). Click plays one,
// and a drag brings its file to every place that takes an audio file.
class LibraryPanel final : public juce::Component, private juce::ListBoxModel, private juce::Timer {
public:
    struct Host {
        std::function<void(const AudioAsset&)> play;
        std::function<void()> silence;
        std::function<void(const LibrarySound&, bool on_track)> add; // To the project, or also on a new track at the playhead.
        std::function<double()> tempo; // BPM of the project at the playhead
        std::function<void()> open_folders;
        std::function<void(const juce::String&)> report;
    };

    LibraryPanel(SampleLibrary& sounds, Theme& appearance, Host connection) : library(sounds), theme(appearance), host(std::move(connection)) {
        setTitle("Sample library");
        list.setModel(this);
        list.setTitle("Library sounds");
        list.setRowHeight(38);
        search.setTitle("Search the sample library");
        search.setTooltip("Words of the name or folder. Also class:kick, root:36, key:Am, tempo:85-95, length:0-2 and confidence:80");
        search.onTextChange = [this] { ask(); };
        search.onEscapeKey = [this] { search.clear(); ask(); };
        for (std::size_t i = 0; i < kinds.size(); ++i) kinds[i]->onClick = [this, i] { choose_kind(kinds[i]->getToggleState() ? 0 : i); };
        kinds[0]->setToggleState(true, juce::dontSendNotification);
        unsure.onClick = [this] { unsure.setToggleState(!unsure.getToggleState(), juce::dontSendNotification); ask(); };
        song_tempo.onClick = [this] { song_tempo.setToggleState(!song_tempo.getToggleState(), juce::dontSendNotification); ask(); };
        classes.setTitle("Class");
        classes.setTooltip("What makes the sound");
        classes.addItem("Any class", 1);
        for (std::size_t i = 0; i < sound_family_names.size(); ++i) classes.addItem("All " + titled(sound_family_names[i]).toLowerCase(), static_cast<int>(i) + first_family);
        classes.addSeparator();
        for (std::size_t i = 0; i < sound_class_names.size(); ++i) classes.addItem(titled(sound_class_names[i]), static_cast<int>(i) + first_class);
        classes.setSelectedId(1, juce::dontSendNotification);
        classes.onChange = [this] { ask(); };
        key.setTitle("Key");
        key.setTooltip("Sounds in this key or its relative one");
        key.addItem("Any key", 1);
        for (int i = 0; i < 24; ++i) key.addItem(key_name({i % 12, i < 12 ? SampleScale::major : SampleScale::minor}), i + 2);
        key.setSelectedId(1, juce::dontSendNotification);
        key.onChange = [this] { ask(); };
        play.onClick = [this] { audition(); };
        correct.onClick = [this] { show_corrections(); };
        add.onClick = [this] { if (const auto* sound = selected()) host.add(*sound, false); };
        place.onClick = [this] { if (const auto* sound = selected()) host.add(*sound, true); };
        folders.onClick = [this] { host.open_folders(); };
        play.setTooltip("Play the sound, or stop it");
        correct.setTooltip("Set the kind, class, root, key or tempo that KJ got wrong");
        for (auto* component : std::initializer_list<juce::Component*>{&list, &search, kinds[0].get(), kinds[1].get(), kinds[2].get(), kinds[3].get(), &song_tempo, &classes, &key, &play,
                                                                       &correct, &add, &place, &folders})
            addAndMakeVisible(component);
        addChildComponent(unsure);
        update_selection();
    }

    ~LibraryPanel() override {
        list.setModel(nullptr);
        workers.removeAllJobs(true, -1); // They read the library, which outlives them, and nothing of this panel.
    }

    void visibilityChanged() override {
        if (!isVisible()) return stopTimer();
        startTimer(500);
        ask();
    }

    void apply_theme() {
        list.setColour(juce::ListBox::backgroundColourId, theme.colors.panel);
        search.setColour(juce::TextEditor::textColourId, theme.colors.ink);
        search.applyColourToAllText(theme.colors.ink);
        search.setTextToShowWhenEmpty("Search sounds", theme.colors.muted);
        repaint();
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(6, 0);
        auto top = bounds.removeFromTop(25);
        folders.setBounds(top.removeFromRight(76).reduced(0, 2));
        search.setBounds(bounds.removeFromTop(26).reduced(0, 1));
        auto row = bounds.removeFromTop(26);
        // Each as wide as its word needs.
        constexpr std::array shares{38, 78, 54, 70};
        for (std::size_t i = 0, left = row.getWidth(), rest = 240; i < kinds.size(); ++i) {
            const auto width = left * shares[i] / rest;
            kinds[i]->setBounds(row.removeFromLeft(static_cast<int>(width)).reduced(1, 2));
            left -= width, rest -= shares[i];
        }
        row = bounds.removeFromTop(26);
        classes.setBounds(row.removeFromLeft(row.getWidth() / 2).reduced(1, 2));
        key.setBounds(row.reduced(1, 2));
        song_tempo.setBounds(bounds.removeFromTop(26).reduced(1, 2));
        row = bounds.removeFromBottom(27);
        add.setBounds(row.removeFromLeft(row.getWidth() / 2).reduced(1));
        place.setBounds(row.reduced(1));
        row = bounds.removeFromBottom(27);
        play.setBounds(row.removeFromLeft(row.getWidth() / 2).reduced(1));
        correct.setBounds(row.reduced(1));
        status_area = bounds.removeFromBottom(20);
        work_area = waiting ? bounds.removeFromBottom(24) : juce::Rectangle<int>{};
        if (unsure.isVisible()) unsure.setBounds(bounds.removeFromBottom(26).reduced(1, 2));
        list.setBounds(bounds);
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, "Library", getLocalBounds().removeFromTop(25).reduced(8, 0), theme.colors.ink, 13, true);
        text(g, status, status_area.reduced(2, 0), refused ? theme.colors.danger : theme.colors.muted, 11);
        if (work_area.isEmpty()) return;
        auto area = work_area.reduced(2, 0);
        const auto bar = area.removeFromBottom(6).withTrimmedBottom(2).toFloat();
        const auto done = 1.0f - static_cast<float>(waiting) / static_cast<float>(std::max<std::size_t>(1, most_waiting));
        text(g, "Listening to your sounds: " + juce::String(static_cast<juce::int64>(waiting)) + " left", area, theme.colors.accent, 11, true);
        g.setColour(theme.colors.backdrop);
        g.fillRoundedRectangle(bar, 2.0f);
        g.setColour(theme.colors.accent);
        g.fillRoundedRectangle(bar.withWidth(bar.getWidth() * done), 2.0f);
    }
    void paintOverChildren(juce::Graphics& g) override {
        if (!items.empty() || !answered) return;
        g.setColour(theme.colors.muted);
        g.setFont(font(12));
        g.drawFittedText(unknown ? "No sound matches for sure. Light the lamp below to see the " + juce::String(static_cast<juce::int64>(unknown)) + " that KJ is not sure about." :
                         filtered() ? juce::String("No sound matches") :
                                      juce::String("Add the folders where you keep your sounds with Folders. KJ never changes the files in them."),
                         list.getBounds().reduced(16), juce::Justification::centred, 5);
    }

    const std::vector<LibrarySound>& shown() const { return items; }
    // The length of the sound that is being dragged out of the list.
    std::optional<SoundFacts> dragged() const { return dragging ? dragged_facts : std::nullopt; }
    bool settled() const { return answered && asked == shown_request; }
    // The answer to the present search at once, without the worker.
    void refresh_now() {
        auto answer = look(library, wanted());
        show(++asked, std::move(answer));
    }

private:
    SampleLibrary& library;
    Theme& theme;
    Host host;
    juce::ListBox list;
    juce::TextEditor search;
    std::array<std::unique_ptr<LampButton>, 4> kinds{std::make_unique<LampButton>(theme, "All", "Sounds of every kind"),
                                                     std::make_unique<LampButton>(theme, "One-shot", "Single hits and notes"),
                                                     std::make_unique<LampButton>(theme, "Loop", "Whole bars that repeat"),
                                                     std::make_unique<LampButton>(theme, "Phrase", "Several events of any other length")};
    LampButton song_tempo{theme, "Song tempo", "Within 4 BPM of the project at the playhead, also at half or double"};
    LampButton unsure{theme, {}, "KJ has no tag for these sounds that your filters could compare, or doubts it. They come after the others"};
    juce::ComboBox classes, key;
    juce::TextButton play{"Play"}, correct{"Correct Tags..."}, add{"Add to Project"}, place{"New Track"}, folders{"Folders..."};
    std::vector<LibrarySound> items;
    std::string selection, playing;
    juce::String status;
    juce::Rectangle<int> status_area, work_area;
    std::size_t unknown{}, waiting{}, most_waiting{}; // Left to analyze, now and when the work began.
    bool refused{}, answered{}, dragging{};
    std::optional<SoundFacts> dragged_facts;
    std::uint64_t asked{}, shown_request{}, seen{}, plays{};
    juce::ThreadPool workers{juce::ThreadPoolOptions{}.withThreadName("KJ library").withNumberOfThreads(2)};

    static constexpr int first_family = 2, first_class = 10; // In the menu of classes
    static juce::String titled(std::string_view word) {
        const juce::String name(word.data(), word.size());
        return name.substring(0, 1).toUpperCase() + name.substring(1);
    }
    static juce::String key_name(const MusicalKey& value) { return juce::String(sample_key_name(value.tonic, value.scale)); }
    // As a filter and a correction take it.
    static std::string key_text(int index) {
        auto name = sample_key_name(index % 12, SampleScale::major);
        return name.substr(0, name.find(' ')) + (index < 12 ? "" : "m");
    }
    bool filtered() const {
        return !search.isEmpty() || song_tempo.getToggleState() || classes.getSelectedId() > 1 || key.getSelectedId() > 1 || !kinds[0]->getToggleState();
    }
    void choose_kind(std::size_t kind) {
        for (std::size_t i = 0; i < kinds.size(); ++i) kinds[i]->setToggleState(i == kind, juce::dontSendNotification);
        ask();
    }
    const LibrarySound* at(int row) const {
        return row >= 0 && static_cast<std::size_t>(row) < items.size() ? &items[static_cast<std::size_t>(row)] : nullptr;
    }
    const LibrarySound* selected() const {
        const auto found = std::ranges::find(items, selection, &LibrarySound::id);
        return found == items.end() ? nullptr : &*found;
    }

    std::string wanted() const {
        constexpr std::array words{"", " kind:one-shot", " kind:loop", " kind:phrase"};
        auto text = search.getText().toStdString();
        for (std::size_t i = 0; i < kinds.size(); ++i) if (kinds[i]->getToggleState()) text += words[i];
        const auto chosen = classes.getSelectedId();
        if (chosen >= first_class) text += " class:" + std::string(sound_class_names[static_cast<std::size_t>(chosen - first_class)]);
        else if (chosen >= first_family) text += " sound:" + std::string(sound_family_names[static_cast<std::size_t>(chosen - first_family)]);
        if (key.getSelectedId() > 1) text += " key:" + key_text(key.getSelectedId() - 2);
        if (song_tempo.getToggleState()) {
            const auto bpm = host.tempo();
            text += " tempo:" + juce::String(std::max(1.0, bpm - 4), 2).toStdString() + "-" + juce::String(bpm + 4, 2).toStdString();
        }
        if (unsure.getToggleState()) text += " unsure:yes";
        return text;
    }

    struct Answer {
        std::vector<LibrarySound> found{};
        std::size_t unknown{};
        juce::String problem{};
    };
    static Answer look(const SampleLibrary& source, const std::string& text) {
        Answer answer;
        try { answer.found = source.list({text, {}}, &answer.unknown); }
        catch (const std::exception& error) { answer.problem = error_text(error); }
        return answer;
    }

    // A library can hold 100,000 files, so the search runs beside the window. Only the last answer counts.
    void ask() {
        const auto request = ++asked;
        seen = library.changes();
        const juce::Component::SafePointer<LibraryPanel> guard(this);
        workers.addJob([&source = library, guard, request, text = wanted()] {
            const auto answer = std::make_shared<Answer>(look(source, text));
            juce::MessageManager::callAsync([guard, request, answer] {
                if (guard && request == guard->asked) guard->show(request, std::move(*answer));
            });
        });
    }

    void show(std::uint64_t request, Answer answer) {
        const auto& problem = answer.problem;
        shown_request = request;
        answered = true;
        refused = problem.isNotEmpty();
        if (!refused) items = std::move(answer.found);
        status = refused ? problem : juce::String(static_cast<juce::int64>(items.size())) + (items.size() == 1 ? " sound" : " sounds");
        if (!refused) unknown = answer.unknown;
        // One word stays in view while it is lit, so that it can be put out again.
        const auto lamp = unsure.getToggleState() ? "Also " + juce::String(static_cast<juce::int64>(unknown)) + " unsure" :
            "Show " + juce::String(static_cast<juce::int64>(unknown)) + " more that " + (unknown == 1 ? "is" : "are") + " unsure";
        unsure.setName(lamp);
        unsure.setButtonText(lamp);
        unsure.setVisible(unknown || unsure.getToggleState());
        const auto work = library.progress();
        waiting = work.analyzing ? work.waiting + 1 : 0;
        most_waiting = waiting ? std::max(most_waiting, waiting) : 0;
        resized();
        list.updateContent();
        const auto row = std::ranges::find(items, selection, &LibrarySound::id);
        if (row == items.end()) list.deselectAllRows();
        else list.selectRow(static_cast<int>(row - items.begin()), true);
        update_selection();
        list.repaint();
        repaint();
    }

    void timerCallback() override {
        if (settled() && seen != library.changes()) ask();
    }

    int getNumRows() override { return static_cast<int>(items.size()); }

    // Values that are likelier to be wrong are dim, and the tooltip gives the chance.
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool active) override {
        const auto* sound = at(row);
        if (!sound) return;
        const auto& palette = theme.colors;
        g.fillAll(active ? palette.well.interpolatedWith(palette.accent, 0.22f) : palette.well);
        text(g, juce::String(sound->name), {8, 1, width - 62, 20}, sound->available ? palette.ink : palette.muted, 13, true);
        text(g, sound->facts ? juce::String(static_cast<double>(sound->facts->frames) / sound->facts->rate, 2) + " s" : juce::String{}, {width - 54, 1, 48, 20},
             palette.muted, 11, false, juce::Justification::centredRight);
        juce::Rectangle<int> line(8, 20, width - 16, height - 20);
        if (!sound->available) return text(g, "Its folder is not connected", line, palette.danger, 11);
        const auto put = [&](const juce::String& value, bool sure) {
            const auto space = juce::GlyphArrangement::getStringWidthInt(font(11), value) + 12;
            text(g, value, line.removeFromLeft(space), sure ? palette.ink : palette.muted.withAlpha(0.6f), 11);
        };
        const auto& tags = sound->tags;
        if (sound->analysis.state == SoundAnalysis::State::waiting && tags == SoundTags{}) return text(g, "Not analyzed yet", line, palette.muted, 11);
        if (tags.kind) put(kind_name(tags.kind->value), sure(*tags.kind));
        if (tags.source) put(titled(sound_class_names[static_cast<std::size_t>(tags.source->value)]), sure(*tags.source));
        else if (tags.family) put(titled(sound_family_names[static_cast<std::size_t>(tags.family->value)]), sure(*tags.family));
        if (tags.root) put(note_name(tags.root->value.note), sure(*tags.root));
        if (tags.key) put(key_name(tags.key->value.key), sure(*tags.key));
        if (tags.tempo) put(tempo_name(tags.tempo->value), sure(*tags.tempo));
    }
    template <typename Value> static bool sure(const Tag<Value>& tag) { return tag.origin == TagOrigin::musician || tag.confidence >= 80; }
    static juce::String kind_name(SoundKind kind) { return kind == SoundKind::one_shot ? "One-shot" : kind == SoundKind::loop ? "Loop" : "Phrase"; }
    static juce::String tempo_name(const SoundTempo& tempo) {
        return juce::String(std::round(static_cast<double>(tempo.milli_bpm) / 100) / 10) + " BPM";
    }

    juce::String getTooltipForRow(int row) override {
        const auto* sound = at(row);
        if (!sound) return {};
        auto result = juce::String(sound->source) + (sound->folder.empty() ? juce::String{} : " / " + juce::String(sound->folder));
        const auto line = [&](const char* name, const juce::String& value, const auto& tag) {
            result += juce::String("\n") + name + ": " + value + (tag.origin == TagOrigin::musician ? juce::String(", set by you") :
                ", " + juce::String(tag.confidence) + "% sure" + (tag.origin == TagOrigin::name ? ", from its name" : ""));
        };
        const auto& tags = sound->tags;
        if (tags.kind) line("Kind", kind_name(tags.kind->value), *tags.kind);
        if (tags.family) line("Sound", titled(sound_family_names[static_cast<std::size_t>(tags.family->value)]), *tags.family);
        if (tags.source) line("Class", titled(sound_class_names[static_cast<std::size_t>(tags.source->value)]), *tags.source);
        if (tags.root) line("Root", note_name(tags.root->value.note), *tags.root);
        if (tags.key) line("Key", key_name(tags.key->value.key) + (tags.key->value.second ? " or " + key_name(*tags.key->value.second) : juce::String{}), *tags.key);
        if (tags.tempo) line("Tempo", tempo_name(tags.tempo->value), *tags.tempo);
        if (!sound->analysis.problem.empty()) result += "\n" + juce::String::fromUTF8(sound->analysis.problem.c_str());
        return result;
    }
    juce::String getNameForRow(int row) override {
        const auto* sound = at(row);
        return sound ? juce::String(sound->name) : juce::String{};
    }

    void selectedRowsChanged(int row) override {
        const auto* sound = at(row);
        selection = sound ? sound->id : std::string{};
        update_selection();
    }
    void update_selection() {
        const auto* sound = selected();
        correct.setEnabled(sound != nullptr);
        for (auto* button : {&play, &add, &place}) button->setEnabled(sound && sound->available);
    }

    void listBoxItemClicked(int, const juce::MouseEvent& event) override {
        if (event.mods.isPopupMenu()) show_corrections();
        else audition();
    }
    void returnKeyPressed(int) override { audition(); }

    // Decoding a long file takes a moment, so it runs beside the window. A newer choice wins.
    void audition() {
        const auto* sound = selected();
        host.silence();
        const auto turn = ++plays;
        if (!sound || !sound->available) return;
        const juce::Component::SafePointer<LibraryPanel> guard(this);
        workers.addJob([&source = library, guard, turn, id = sound->id] {
            auto loaded = std::make_shared<SampleLibrary::Loaded>();
            juce::String problem;
            try { *loaded = source.load(id); }
            catch (const std::exception& error) { problem = error_text(error); }
            juce::MessageManager::callAsync([guard, turn, loaded, problem] {
                if (!guard || turn != guard->plays || !guard->isShowing()) return;
                if (problem.isNotEmpty()) return guard->host.report(problem);
                guard->host.play(AudioAsset{{1}, loaded->name, loaded->content->metadata(), loaded->content});
            });
        });
    }

    // The file itself travels, so the arrangement, the Sampler, Drum and effects take it as from the file manager.
    juce::var getDragSourceDescription(const juce::SparseSet<int>& rows) override {
        const auto* sound = rows.isEmpty() ? nullptr : at(rows[0]);
        if (!sound || dragging) return {};
        const auto file = library.file(sound->id);
        if (file.empty()) return {};
        dragging = true;
        dragged_facts = sound->facts;
        const juce::Component::SafePointer<LibraryPanel> guard(this);
        const auto utf8 = file.u8string();
        const auto name = juce::String::fromUTF8(reinterpret_cast<const char*>(utf8.data()), static_cast<int>(utf8.size()));
        juce::MessageManager::callAsync([guard, name] {
            if (!guard) return;
            const auto started = juce::DragAndDropContainer::performExternalDragDropOfFiles({name}, false, guard.getComponent(), [guard] { if (guard) guard->dragging = false; });
            if (guard && !started) guard->dragging = false;
        });
        return {};
    }

    void set(const std::string& id, const char* tag, const std::string& value) {
        try { library.set_tag(id, tag, value); }
        catch (const std::exception& error) { host.report(error_text(error)); }
        ask();
    }

    void show_corrections() {
        const auto* sound = selected();
        if (!sound) return;
        const auto id = sound->id;
        const auto& tags = sound->tags;
        const juce::Component::SafePointer<LibraryPanel> guard(this);
        const auto item = [&](juce::PopupMenu& menu, const juce::String& label, const char* tag, const std::string& value, bool ticked = false) {
            menu.addItem(label, true, ticked, [guard, id, tag, value] { if (guard) guard->set(id, tag, value); });
        };
        // Every tag can be absent, or return to the detected value.
        const auto finish = [&](juce::PopupMenu& menu, const char* tag, bool absent) {
            menu.addSeparator();
            item(menu, "None", tag, "none", absent);
            item(menu, "Use Detected", tag, "");
        };
        juce::PopupMenu menu, kind, family, class_menu, root, scale, tempo;
        item(kind, "One-shot", "kind", "one-shot", tags.kind && tags.kind->value == SoundKind::one_shot);
        item(kind, "Loop", "kind", "loop", tags.kind && tags.kind->value == SoundKind::loop);
        item(kind, "Phrase", "kind", "phrase", tags.kind && tags.kind->value == SoundKind::phrase);
        finish(kind, "kind", !tags.kind);
        for (std::size_t i = 0; i < sound_family_names.size(); ++i)
            item(family, titled(sound_family_names[i]), "sound", std::string(sound_family_names[i]), tags.family && static_cast<std::size_t>(tags.family->value) == i);
        finish(family, "sound", !tags.family);
        for (std::size_t i = 0; i < sound_class_names.size(); ++i)
            item(class_menu, titled(sound_class_names[i]), "class", std::string(sound_class_names[i]), tags.source && static_cast<std::size_t>(tags.source->value) == i);
        finish(class_menu, "class", !tags.source);
        for (int octave = 0; octave < 10; ++octave) {
            juce::PopupMenu notes;
            for (int note = 12 * octave + 12; note < std::min(128, 12 * octave + 24); ++note)
                item(notes, note_name(note), "root", std::to_string(note), tags.root && tags.root->value.note == note);
            root.addSubMenu("Octave " + juce::String(octave), notes);
        }
        finish(root, "root", !tags.root);
        for (int i = 0; i < 24; ++i) {
            const MusicalKey value{i % 12, i < 12 ? SampleScale::major : SampleScale::minor};
            item(scale, key_name(value), "key", key_text(i), tags.key && tags.key->value.key == value);
        }
        finish(scale, "key", !tags.key);
        if (tags.tempo) {
            const auto bpm = static_cast<double>(tags.tempo->value.milli_bpm) / 1000;
            for (const auto& [label, value] : {std::pair("Half: ", bpm / 2), std::pair("Double: ", bpm * 2)})
                if (value >= 20 && value <= 400) item(tempo, label + juce::String(value, 2), "tempo", juce::String(value, 3).toStdString());
        }
        const auto song = host.tempo();
        item(tempo, "As the project: " + juce::String(song, 2), "tempo", juce::String(song, 3).toStdString());
        finish(tempo, "tempo", !tags.tempo);
        menu.addSubMenu("Kind", kind);
        menu.addSubMenu("Class", class_menu);
        menu.addSubMenu("Sound", family);
        menu.addSubMenu("Root", root);
        menu.addSubMenu("Key", scale);
        menu.addSubMenu("Tempo", tempo);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(correct));
    }
};

} // namespace kj::ui
