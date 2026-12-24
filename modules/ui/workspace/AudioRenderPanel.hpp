#pragma once

#include "../components/LampButton.hpp"
#include "../core/AudioRenderTask.hpp"
#include "../core/Text.hpp"
#include "../inspector/DeviceControl.hpp"
#include "RenderPanel.hpp"

#include <functional>
#include <optional>
#include <set>

namespace kj::ui {

// What the musician last chose in the Render to Audio window.
struct AudioRenderSettings {
    enum class Range { whole, selection, section, items };
    Range range{Range::whole};
    std::string section;
    unsigned sample_rate{48'000};
    bool before_effects{}, tail{true}, place{true}, mute_original{true};
};

// RENDER-001 (#152): turns a track, group or the master into audio of the same project. The panel composes one render
// request and its placement. The workspace runs, cancels and commits the work.
class AudioRenderPanel final : public juce::Component {
public:
    static constexpr int panel_width = 660, panel_height = 456;

    AudioRenderPanel(Theme& appearance, AudioRenderSettings initial)
        : settings(std::move(initial)), theme(appearance), back(appearance), display(*this) {
        setTitle("Render to Audio");
        addAndMakeVisible(back);
        const auto choose = [this](Bank& bank, std::initializer_list<std::pair<const char*, const char*>> items,
                                   std::function<void(int)> pick) {
            for (const auto& [label, help] : items) {
                auto& button = *bank.emplace_back(std::make_unique<LampButton>(theme, label, help));
                button.onClick = [this, pick, index = static_cast<int>(bank.size()) - 1] {
                    pick(index);
                    changed();
                };
                back.addAndMakeVisible(button);
            }
        };
        choose(range, {{"ALL", "From the first to the last sound of the source"},
                       {"TIME SELECTION", "The time selected on the arrangement ruler"},
                       {"SECTION", "A named section of the arrangement"},
                       {"SELECTED CLIPS", "Only the selected clips and audio items of this track, heard alone"}},
               [this](int index) { settings.range = static_cast<AudioRenderSettings::Range>(index); });
        choose(capture, {{"AFTER EFFECTS", "The sound of the channel with its effects, volume and pan"},
                         {"BEFORE EFFECTS", "The instrument and audio items alone, without effects, volume and pan"}},
               [this](int index) { settings.before_effects = index == 1; });
        choose(tail, {{"KEEP THE TAIL", "Reverbs, echoes and releases ring out after the end of the range"},
                      {"CUT AT THE END", "Exact length of the range, for loops"}},
               [this](int index) { settings.tail = index == 0; });
        choose(rate, {{"44.1 kHz", "CD and most streaming services"}, {"48 kHz", "Video and most projects"},
                      {"88.2 kHz", "Twice 44.1 kHz"}, {"96 kHz", "Twice 48 kHz"}},
               [this](int index) {
                   settings.sample_rate = static_cast<unsigned>(RenderSettings::rates[static_cast<std::size_t>(index)]);
               });
        choose(result, {{"NEW TRACK", "Adds the audio to the library and places it on a new track, where it was rendered"},
                        {"LIBRARY ONLY", "Adds the audio to the library, ready for the Sampler or the arrangement"}},
               [this](int index) { settings.place = index == 0; });
        choose(original, {{"MUTE ORIGINAL", "Mutes the whole original track, or turns the fader of a group down"},
                          {"KEEP ORIGINAL", "The original goes on playing"}},
               [this](int index) { settings.mute_original = index == 0; });

        sources.setTitle("Source to render");
        sources.onChange = [this] {
            if (const auto index = sources.getSelectedItemIndex(); index >= 0) {
                channel = channels[static_cast<std::size_t>(index)];
                changed();
            }
        };
        sections.setTitle("Section to render");
        sections.onChange = [this] {
            if (const auto index = sections.getSelectedItemIndex(); index >= 0) {
                settings.section = section_names[static_cast<std::size_t>(index)];
                settings.range = AudioRenderSettings::Range::section;
                changed();
            }
        };
        name.setTitle("Audio name");
        name.setInputRestrictions(120);
        name.setJustification(juce::Justification::centredLeft);
        name.onTextChange = [this] { update(); };
        name.onReturnKey = [this] { if (start.isEnabled()) start.onClick(); };
        start.setTooltip("Renders in the background. You can go on editing");
        start.onClick = [this] { if (active()) { if (cancel) cancel(); } else if (render) render(); };
        progress.setTitle("Render progress");
        for (auto* child : std::initializer_list<juce::Component*>{&sources, &sections, &name}) back.addAndMakeVisible(child);
        addAndMakeVisible(display);
        addAndMakeVisible(start);
        addChildComponent(progress);
        apply_theme();
        setSize(panel_width, panel_height);
    }

    // The project, time selection and selected items the next render would use.
    void show(std::shared_ptr<const Project> current, std::optional<std::pair<Tick, Tick>> time, std::set<std::uint64_t> items) {
        if (current == project && time == selection && items == chosen_items) return;
        project = std::move(current);
        selection = time;
        chosen_items = std::move(items);
        fill();
        update();
    }

    // Chooses the source and, for selected clips, the range.
    void choose_source(std::uint64_t id, bool items) {
        channel = id;
        if (items) settings.range = AudioRenderSettings::Range::items;
        else if (settings.range == AudioRenderSettings::Range::items) settings.range = AudioRenderSettings::Range::whole;
        fill();
        changed();
    }

    // Follows the render that this panel started, on the message thread.
    void follow(std::shared_ptr<AudioRenderTask> started) {
        task = std::move(started);
        finished = false;
        announced = true;
        update();
    }
    // Another render or export holds the only slot while `busy`.
    void tick(bool busy) {
        if (const bool blocked = busy && !active(); blocked != display_blocked) {
            display_blocked = blocked;
            update();
        }
        if (!task || finished) return;
        if (task->state != AudioRenderTask::State::running) {
            finished = true;
            update();
            return;
        }
        const auto total = task->total.load(std::memory_order_relaxed);
        const auto done = task->completed.load(std::memory_order_relaxed);
        fraction = total ? std::min(1.0, static_cast<double>(done) / static_cast<double>(total)) : -1.0;
    }

    // Shows why a render could not start.
    void refuse(const juce::String& reason) {
        display.message = reason;
        display.error = true;
        display.repaint();
    }

    juce::String summary() const { return display.message; }

    // Throws when the chosen range does not exist in the project.
    ChannelRenderRequest request() const {
        ChannelRenderRequest made{.channel = channel, .before_effects = settings.before_effects, .tail = settings.tail,
                                  .sample_rate = settings.sample_rate};
        if (settings.range == AudioRenderSettings::Range::selection && selection)
            made.range = TickRange{selection->first, selection->second};
        else if (settings.range == AudioRenderSettings::Range::section) made.range = section_range(*project, settings.section);
        else if (settings.range == AudioRenderSettings::Range::items) made.items = own_items();
        return made;
    }
    RenderPlacement placement() const {
        return {.channel = channel, .before_effects = settings.before_effects, .name = name.getText().trim().toStdString(),
                .place = settings.place, .mute_original = settings.mute_original && channel != 0};
    }

    void apply_theme() {
        // An open list or text field keeps the colours it was created with.
        sendLookAndFeelChange();
        name.applyColourToAllText(theme.colors.ink);
        start.setColour(juce::TextButton::buttonColourId, theme.colors.accent);
        start.setColour(juce::TextButton::textColourOffId, theme.colors.well);
        progress.setColour(juce::ProgressBar::foregroundColourId, theme.colors.accent);
        progress.setColour(juce::ProgressBar::backgroundColourId, theme.colors.backdrop);
        repaint();
    }

    void resized() override {
        auto area = getLocalBounds().reduced(12);
        auto footer = area.removeFromBottom(34);
        start.setBounds(footer.removeFromRight(130));
        footer.removeFromRight(10);
        progress.setBounds(footer.reduced(0, 7));
        area.removeFromBottom(10);
        display.setBounds(area.removeFromBottom(74));
        area.removeFromBottom(gap);
        back.setBounds(area);

        back.panels.clear();
        auto inner = back.getLocalBounds();
        const auto panel = [&](juce::Rectangle<int> bounds, const char* title) {
            back.panels.push_back({bounds, title});
            return bounds.withTrimmedTop(ControlPanels::header).reduced(12, 11);
        };
        const auto row = [](juce::Rectangle<int> bounds, Bank& bank, int width) {
            for (auto& button : bank) {
                button->setBounds(bounds.removeFromLeft(width));
                bounds.removeFromLeft(4);
            }
            return bounds;
        };
        auto source = panel(inner.removeFromTop(107), "Source");
        auto line = source.removeFromTop(27);
        sources.setBounds(line.removeFromLeft(302));
        row(line.withTrimmedLeft(10), capture, 146);
        source.removeFromTop(6);
        sections.setBounds(row(source.removeFromTop(27), range, 120).withTrimmedLeft(4));
        inner.removeFromTop(gap);

        auto middle = inner.removeFromTop(74);
        auto ending = panel(middle.removeFromLeft(284), "Tail");
        row(ending, tail, 126);
        middle.removeFromLeft(gap);
        row(panel(middle, "Sample Rate"), rate, 76);
        inner.removeFromTop(gap);

        auto made = panel(inner, "Result");
        name.setBounds(made.removeFromTop(27));
        made.removeFromTop(6);
        line = made.removeFromTop(27);
        const auto rest = row(line, result, 126).withTrimmedLeft(24);
        row(rest, original, 132);
    }

    void paint(juce::Graphics& g) override { g.fillAll(theme.colors.panel); }

    AudioRenderSettings settings;
    std::function<void()> render, cancel, settings_changed;

private:
    using Bank = std::vector<std::unique_ptr<LampButton>>;
    static constexpr int gap = 8;

    // Readouts of the next render, and its outcome.
    class Display final : public juce::Component {
    public:
        explicit Display(AudioRenderPanel& panel) : host(panel) { setTitle("Render to Audio summary"); }
        void paint(juce::Graphics& g) override {
            const auto& p = host.theme.colors;
            const auto area = getLocalBounds();
            g.setColour(p.backdrop);
            g.fillRoundedRectangle(area.toFloat(), 4.0f);
            g.setColour(p.line);
            g.drawRoundedRectangle(area.toFloat().reduced(0.5f), 4.0f, 1.0f);
            auto rows = area.reduced(12, 6);
            auto top = rows.removeFromTop(36);
            const auto width = top.getWidth() / std::max(1, static_cast<int>(cells.size()));
            for (const auto& [label, value] : cells) {
                auto cell = top.removeFromLeft(width);
                text(g, label, cell.removeFromTop(13), p.muted, 10, true);
                text(g, value, cell, p.accent, 15, true);
            }
            auto line = rows.removeFromBottom(20);
            const auto lamp = juce::Rectangle<float>(7, 7).withCentre({static_cast<float>(line.getX()) + 4.0f, static_cast<float>(line.getCentreY())});
            g.setColour(error ? p.danger : attention ? p.focus : p.meter);
            g.fillEllipse(lamp);
            text(g, message, line.withTrimmedLeft(16), error ? p.danger : attention ? p.focus : p.ink, 12);
        }
        std::vector<std::pair<juce::String, juce::String>> cells;
        juce::String message;
        bool attention{}, error{};

    private:
        AudioRenderPanel& host;
    };

    bool active() const { return task && task->state == AudioRenderTask::State::running; }

    void changed() {
        announced = false; // The readiness message replaces the outcome of the last render.
        update();
        if (settings_changed) settings_changed();
    }

    // The selected clips and audio items that belong to the source.
    std::vector<std::uint64_t> own_items() const {
        std::vector<std::uint64_t> own;
        const auto track = std::ranges::find(project->tracks, TrackId{channel}, &Track::id);
        if (!channel || track == project->tracks.end()) return own;
        for (const auto& clip : track->clips) if (chosen_items.contains(clip.id.value)) own.push_back(clip.id.value);
        for (const auto& region : track->regions) if (chosen_items.contains(region.id.value)) own.push_back(region.id.value);
        return own;
    }

    void fill() {
        if (!project) return;
        channels.clear();
        sources.clear(juce::dontSendNotification);
        const auto add = [this](std::uint64_t id, const juce::String& label) {
            channels.push_back(id);
            sources.addItem(label, static_cast<int>(channels.size()));
        };
        for (const auto& track : project->tracks) add(track.id.value, juce::String::fromUTF8(track.name.c_str()));
        if (!project->groups.empty()) sources.addSeparator();
        for (const auto& group : project->groups) add(group.id.value, "Group: " + juce::String::fromUTF8(group.name.c_str()));
        sources.addSeparator();
        add(0, "Master");
        if (std::ranges::find(channels, channel) == channels.end()) channel = channels.front();
        section_names.clear();
        sections.clear(juce::dontSendNotification);
        for (const auto& marker : project->markers) {
            if (!marker.length.value) continue;
            section_names.push_back(marker.name);
            sections.addItem(juce::String::fromUTF8(marker.name.c_str()), static_cast<int>(section_names.size()));
        }
        if (std::ranges::find(section_names, settings.section) == section_names.end())
            settings.section = section_names.empty() ? std::string{} : section_names.front();
    }

    static juce::String clock(double seconds) {
        const auto tenths = static_cast<juce::int64>(std::llround(seconds * 10));
        return juce::String(tenths / 600) + ":" + juce::String(tenths / 10 % 60).paddedLeft('0', 2) + "." + juce::String(tenths % 10);
    }

    void update() {
        if (!project) return;
        using Range = AudioRenderSettings::Range;
        const bool items = !own_items().empty();
        if ((settings.range == Range::items && !items) || (settings.range == Range::selection && !selection) ||
            (settings.range == Range::section && section_names.empty()))
            settings.range = Range::whole;
        const auto light = [](Bank& bank, std::size_t chosen) {
            for (std::size_t i = 0; i < bank.size(); ++i) bank[i]->setToggleState(i == chosen, juce::dontSendNotification);
        };
        light(range, static_cast<std::size_t>(settings.range));
        light(capture, settings.before_effects ? 1 : 0);
        light(tail, settings.tail ? 0 : 1);
        light(rate, static_cast<std::size_t>(std::ranges::find(RenderSettings::rates, static_cast<int>(settings.sample_rate)) -
                                             RenderSettings::rates.begin()));
        light(result, settings.place ? 0 : 1);
        light(original, settings.mute_original && channel ? 0 : 1);
        range[1]->setEnabled(selection.has_value());
        range[2]->setEnabled(!section_names.empty());
        range[3]->setEnabled(items);
        original[0]->setEnabled(channel != 0);
        sections.setEnabled(!section_names.empty());
        sections.setTextWhenNothingSelected(section_names.empty() ? "No sections" : "");
        sources.setSelectedItemIndex(static_cast<int>(std::ranges::find(channels, channel) - channels.begin()), juce::dontSendNotification);
        const auto section = std::ranges::find(section_names, settings.section);
        sections.setSelectedItemIndex(section == section_names.end() ? -1 : static_cast<int>(section - section_names.begin()),
                                      juce::dontSendNotification);
        // The proposal follows the source until the musician types a name.
        if (name.getText() == proposal) {
            proposal = juce::String::fromUTF8(checked_placement(*project, {.channel = channel}).name.c_str());
            name.setText(proposal, juce::dontSendNotification);
        }

        display.error = display.attention = false;
        bool ready = false;
        const auto rate_text = juce::String(settings.sample_rate / 1000.0) + " kHz";
        try {
            const auto ticks = channel_render_range(*project, request());
            (void) checked_placement(*project, placement());
            ready = true;
            const auto milliseconds = TempoIndex::milliseconds(project->tempos);
            const auto length = static_cast<double>(milliseconds.frame(ticks.end).value - milliseconds.frame(ticks.start).value) / 1000.0;
            const auto first = MeterIndex(project->meters).position(ticks.start);
            display.cells = {{settings.tail ? "LENGTH, PLUS TAIL" : "LENGTH", clock(length)}, {"STARTS AT", "Bar " + juce::String(first.bar)},
                             {"FORMAT", "32-bit float"}, {"SAMPLE RATE", rate_text}};
            display.message = "Ready to render. One Undo takes everything back";
        } catch (const std::exception& e) {
            display.cells = {{"LENGTH", "-"}, {"STARTS AT", "-"}, {"FORMAT", "32-bit float"}, {"SAMPLE RATE", rate_text}};
            display.message = error_text(e);
            display.error = true;
        }
        if (active()) {
            display.message = "Rendering. You can go on editing";
            display.attention = display.error = false;
        } else if (task && announced) {
            const bool complete = task->state == AudioRenderTask::State::completed;
            display.error = task->state == AudioRenderTask::State::failed;
            display.attention = !complete && !display.error;
            if (complete) {
                display.message = "Rendered " + juce::String::fromUTF8(task->placement.name.c_str()) + ", " +
                    clock(static_cast<double>(task->media.frames) / task->media.rate) +
                    (task->audio.tail_truncated ? ". It still sounded at the longest tail, so the end is cut" : "");
                display.attention = task->audio.tail_truncated;
            } else display.message = display.error ? juce::String::fromUTF8(task->error.c_str()) : juce::String("Cancelled. The project is unchanged");
        }
        start.setButtonText(active() ? "Cancel" : "Render");
        start.setEnabled(active() || (ready && !display_blocked && name.getText().trim().isNotEmpty()));
        progress.setVisible(active());
        display.repaint();
    }

    Theme& theme;
    ControlPanels back;
    Bank range, capture, tail, rate, result, original;
    juce::ComboBox sources, sections;
    std::vector<std::uint64_t> channels;
    std::vector<std::string> section_names;
    juce::TextEditor name;
    juce::TextButton start{"Render"};
    double fraction{-1.0};
    juce::ProgressBar progress{fraction};
    Display display;
    juce::TooltipWindow tips{this};
    std::shared_ptr<const Project> project;
    std::optional<std::pair<Tick, Tick>> selection;
    std::set<std::uint64_t> chosen_items;
    std::uint64_t channel{};
    std::shared_ptr<AudioRenderTask> task;
    juce::String proposal;
    bool finished{}, announced{}, display_blocked{};
};

} // namespace kj::ui
