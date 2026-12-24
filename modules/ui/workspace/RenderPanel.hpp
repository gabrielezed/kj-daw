#pragma once

#include "../components/LampButton.hpp"
#include "../core/WaveExportTask.hpp"
#include "../core/Text.hpp"
#include "../inspector/DeviceControl.hpp"

#include <functional>
#include <optional>

namespace kj::ui {

// What the musician last chose in the Render window. Everything but the range survives a restart.
struct RenderSettings {
    enum class Range { whole, selection, section };
    enum class Existing { ask, replace, number };
    Range range{Range::whole};
    std::string section;
    unsigned sample_rate{48'000};
    WaveExportOptions options{.dither = true, .tail = WaveTail::trim, .measure = true};
    Existing existing{Existing::ask};
    juce::File folder; // Empty until the musician chooses one: the project's folder is then proposed.

    void load(juce::PropertiesFile& store) {
        const auto rate = store.getIntValue("renderRate", 48'000);
        if (std::ranges::find(rates, rate) != rates.end()) sample_rate = static_cast<unsigned>(rate);
        try {
            WaveExportOptions stored{.dither = store.getBoolValue("renderDither", true), .measure = true};
            stored.samples = parse_wave_samples(store.getValue("renderSamples", "pcm16").toStdString());
            stored.tail = parse_wave_tail(store.getValue("renderTail", "trim").toStdString());
            stored.silence_db = store.getIntValue("renderSilenceDb", wave_silence_default_db);
            if (stored.samples == WaveSamples::float32) stored.dither = false;
            if (stored.tail == WaveTail::automatic) stored.tail = WaveTail::trim;
            validate_wave_options(stored, true);
            options = stored;
        } catch (const Error&) {} // Settings of another version keep their defaults.
        existing = static_cast<Existing>(std::clamp(store.getIntValue("renderExisting", 0), 0, 2));
        const auto path = store.getValue("renderFolder");
        if (juce::File::isAbsolutePath(path) && juce::File(path).isDirectory()) folder = juce::File(path);
    }
    void save(juce::PropertiesFile& store) const {
        const auto text = [](std::string_view value) { return juce::String(std::string(value)); };
        store.setValue("renderRate", static_cast<int>(sample_rate));
        store.setValue("renderSamples", text(wave_samples_name(options.samples)));
        store.setValue("renderDither", options.dither);
        store.setValue("renderTail", text(wave_tail_name(options.tail)));
        store.setValue("renderSilenceDb", options.silence_db);
        store.setValue("renderExisting", static_cast<int>(existing));
        store.setValue("renderFolder", folder.getFullPathName());
    }
    static constexpr std::array rates{44'100, 48'000, 88'200, 96'000};
};

// EXPORT-002 (#148): every choice of a render in one place. The panel composes the options of the public
// export and shows its estimate, progress and measurements. The workspace starts and cancels the work.
class RenderPanel final : public juce::Component {
public:
    static constexpr int panel_width = 660, panel_height = 548;

    RenderPanel(Theme& appearance, RenderSettings initial)
        : settings(std::move(initial)), theme(appearance), back(appearance),
          solo(appearance, "SOLO ONLY", "Renders only what Solo leaves audible. Otherwise Solo is for listening and the file holds every track"),
          dither(appearance), display(*this) {
        setTitle("Render");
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
        choose(range, {{"WHOLE PROJECT", "From the start to the end of the arrangement"},
                       {"TIME SELECTION", "The time selected on the arrangement ruler"},
                       {"SECTION", "A named section of the arrangement"}},
               [this](int index) { settings.range = static_cast<RenderSettings::Range>(index); });
        choose(samples, {{"16-BIT", "PCM. Compact, plays everywhere"}, {"24-BIT", "PCM. More headroom for further work"},
                         {"32-BIT FLOAT", "Keeps levels above 0 dBFS without clipping"}},
               [this](int index) {
                   settings.options.samples = static_cast<WaveSamples>(index);
                   if (settings.options.samples == WaveSamples::float32) settings.options.dither = false;
               });
        choose(rate, {{"44.1 kHz", "CD and most streaming services"}, {"48 kHz", "Video and most projects"},
                      {"88.2 kHz", "Twice 44.1 kHz"}, {"96 kHz", "Twice 48 kHz"}},
               [this](int index) {
                   settings.sample_rate = static_cast<unsigned>(RenderSettings::rates[static_cast<std::size_t>(index)]);
               });
        choose(tail, {{"STOP WHEN SILENT", "Lets reverbs and echoes fade for up to 60 seconds, then ends the file shortly after the sound falls below the threshold"},
                      {"FULL TAIL", "Follows reverbs and echoes until they fade, up to 60 seconds, and keeps at least the length the effects declare"},
                      {"CUT AT THE END", "Exact length of the range, for loops"}},
               [this](int index) { settings.options.tail = tails[static_cast<std::size_t>(index)]; });
        choose(existing, {{"ASK", "Asks before it replaces a file"}, {"REPLACE", "Replaces the file when the render is complete"},
                          {"KEEP BOTH", "Adds a number to the new file name"}},
               [this](int index) { settings.existing = static_cast<RenderSettings::Existing>(index); });

        sections.setTitle("Section to render");
        sections.onChange = [this] {
            if (const auto index = sections.getSelectedItemIndex(); index >= 0) {
                settings.section = section_names[static_cast<std::size_t>(index)];
                settings.range = RenderSettings::Range::section;
                changed();
            }
        };
        solo.setTitle("Apply Solo");
        solo.onClick = [this] { settings.options.solo = !settings.options.solo; changed(); };
        dither.setTitle("Dither");
        dither.setTooltip("Adds very quiet noise that hides rounding in quiet passages. For 16-bit and 24-bit files");
        dither.onClick = [this] { settings.options.dither = dither.getToggleState(); changed(); };
        dither_label.setText("Dither", juce::dontSendNotification);
        dither_label.setJustificationType(juce::Justification::centredTop);
        dither_label.setFont(font(11.5f));
        dither_label.setBorderSize({});
        existing_label.setText("If the file exists", juce::dontSendNotification);
        existing_label.setFont(font(12));
        existing_label.setBorderSize({});
        folder.setFont(font(12));
        folder.setBorderSize({});
        threshold.setTitle("Silence threshold");
        threshold.setTooltip("Sound below this level counts as silence");
        threshold.setRange(wave_silence_min_db, wave_silence_max_db, 1);
        threshold.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
        threshold.setTextValueSuffix(" dB");
        threshold.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 70, 18);
        threshold.setDoubleClickReturnValue(true, wave_silence_default_db);
        threshold.setWantsKeyboardFocus(true);
        threshold.onValueChange = [this] {
            settings.options.silence_db = juce::roundToInt(threshold.getValue());
            changed();
        };
        name.setTitle("File name");
        name.setInputRestrictions(120);
        name.setJustification(juce::Justification::centredLeft);
        name.onTextChange = [this] { update(); };
        name.onReturnKey = [this] { if (start.isEnabled()) start.onClick(); };
        folder.setTitle("Destination folder");
        folder.setMinimumHorizontalScale(0.7f);
        browse.setTooltip("Choose the destination folder");
        browse.onClick = [this] { if (choose_folder) choose_folder(); };
        start.setTooltip("Renders in the background. You can go on editing");
        start.onClick = [this] { if (active()) { if (cancel) cancel(); } else if (render) render(); };
        reveal.setTooltip("Show the rendered file in its folder");
        reveal.onClick = [this] { if (task && show_file) show_file(task->path); };
        progress.setTitle("Render progress");
        for (auto* child : std::initializer_list<juce::Component*>{&sections, &solo, &dither, &dither_label, &existing_label, &threshold, &name, &folder, &browse})
            back.addAndMakeVisible(child);
        addAndMakeVisible(display);
        addAndMakeVisible(start);
        addChildComponent(progress);
        addChildComponent(reveal);
        apply_theme();
        setSize(panel_width, panel_height);
    }

    // The project and time selection the next render would use.
    void show(std::shared_ptr<const Project> current, const juce::String& current_title,
              std::optional<std::pair<Tick, Tick>> time, const juce::File& project_folder) {
        if (current == project && current_title == title && time == selection && project_folder == home) return;
        project = std::move(current);
        selection = time;
        home = project_folder;
        title = current_title;
        section_names.clear();
        sections.clear(juce::dontSendNotification);
        for (const auto& marker : project->markers) {
            if (!marker.length.value) continue;
            section_names.push_back(marker.name);
            sections.addItem(juce::String::fromUTF8(marker.name.c_str()), static_cast<int>(section_names.size()));
        }
        if (std::ranges::find(section_names, settings.section) == section_names.end())
            settings.section = section_names.empty() ? std::string{} : section_names.front();
        if ((settings.range == RenderSettings::Range::section && section_names.empty()) ||
            (settings.range == RenderSettings::Range::selection && !selection))
            settings.range = RenderSettings::Range::whole;
        update();
    }

    // Follows the export that this panel started, on the message thread.
    void follow(std::shared_ptr<WaveExportTask> started) {
        task = std::move(started);
        const auto file = task->path.filename().u8string();
        output_name.assign(file.begin(), file.end());
        fraction = -1;
        finished = false;
        announced = true;
        update();
    }
    // Another export, such as one an agent asked for, holds the only slot while `busy`.
    void tick(bool busy) {
        if (const bool blocked = busy && !active(); blocked != display_blocked) {
            display_blocked = blocked;
            update();
        }
        if (!task || finished) return;
        if (task->state != WaveExportTask::State::running) {
            finished = true;
            update();
            return;
        }
        const auto total = task->total.load(std::memory_order_relaxed);
        const auto done = task->completed.load(std::memory_order_relaxed);
        fraction = task->stage.load(std::memory_order_acquire) == ExportStage::rendering && total
            ? std::min(1.0, static_cast<double>(done) / static_cast<double>(total)) : -1.0;
    }

    // Shows why a render could not start.
    void refuse(const juce::String& reason) {
        display.message = reason;
        display.error = true;
        display.repaint();
    }

    void set_folder(const juce::File& chosen) {
        settings.folder = chosen;
        changed();
    }
    juce::File destination_folder() const { return settings.folder == juce::File{} ? home : settings.folder; }
    juce::String summary() const { return display.message; }
    juce::String file_name() const { return name.getText().trim(); }

    // Throws when the chosen range does not exist in the project.
    std::optional<TickRange> ticks() const {
        if (settings.range == RenderSettings::Range::section) return section_range(*project, settings.section);
        if (settings.range == RenderSettings::Range::selection && selection) {
            const Tick end{std::min(selection->second.value, playback_extent(*project).value)};
            if (end <= selection->first) throw Error(ErrorCode::invalid, "The time selection starts after the end of the arrangement");
            return TickRange{selection->first, end};
        }
        return std::nullopt;
    }

    void apply_theme() {
        for (auto id : {juce::Slider::textBoxOutlineColourId, juce::Slider::textBoxBackgroundColourId})
            threshold.setColour(id, juce::Colours::transparentBlack);
        for (auto* label : {&folder, &dither_label, &existing_label}) label->setColour(juce::Label::textColourId, theme.colors.muted);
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
        reveal.setBounds(footer.removeFromRight(140));
        progress.setBounds(footer.withTrimmedRight(reveal.isVisible() ? 10 : -140).reduced(0, 7));
        area.removeFromBottom(10);
        display.setBounds(area.removeFromBottom(112));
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
        auto source = panel(inner.removeFromTop(74), "Range");
        solo.setBounds(source.removeFromRight(92));
        sections.setBounds(row(source, range, 122).withTrimmedLeft(4).withTrimmedRight(8));
        inner.removeFromTop(gap);

        auto middle = inner.removeFromTop(132);
        auto format = panel(middle.removeFromLeft(384), "Format");
        middle.removeFromLeft(gap);
        const auto lamp = format.removeFromRight(56).withTrimmedTop(-8);
        dither.setBounds(lamp.withHeight(62));
        dither_label.setBounds(lamp.withTrimmedTop(63).withHeight(16));
        row(format.removeFromTop(29), samples, 96);
        format.removeFromTop(8);
        row(format.removeFromTop(29), rate, 71);
        auto ending = panel(middle, "Tail");
        threshold.setBounds(ending.removeFromRight(76).withTrimmedTop(-6).withTrimmedBottom(-4));
        ending.removeFromRight(6);
        for (auto& button : tail) {
            button->setBounds(ending.removeFromTop(23));
            ending.removeFromTop(4);
        }
        inner.removeFromTop(gap);

        auto file = panel(inner, "File");
        auto line = file.removeFromTop(27);
        browse.setBounds(line.removeFromRight(130));
        name.setBounds(line.withTrimmedRight(10));
        file.removeFromTop(3);
        folder.setBounds(file.removeFromTop(22));
        file.removeFromTop(5);
        line = file.removeFromTop(27);
        existing_label.setBounds(line.removeFromLeft(130));
        row(line, existing, 100);
    }

    void paint(juce::Graphics& g) override { g.fillAll(theme.colors.panel); }

    RenderSettings settings;
    std::function<void()> render, cancel, choose_folder, settings_changed;
    std::function<void(const std::filesystem::path&)> show_file;

private:
    using Bank = std::vector<std::unique_ptr<LampButton>>;
    static constexpr int gap = 8;
    static constexpr std::array tails{WaveTail::trim, WaveTail::full, WaveTail::cut};

    // Readouts of the next render and of the last one, like the display of a hardware recorder.
    class Display final : public juce::Component {
    public:
        explicit Display(RenderPanel& panel) : host(panel) { setTitle("Render summary"); }
        struct Cell { juce::String label, value; bool alert{}; };
        void paint(juce::Graphics& g) override {
            const auto& p = host.theme.colors;
            const auto area = getLocalBounds();
            g.setColour(p.backdrop);
            g.fillRoundedRectangle(area.toFloat(), 4.0f);
            g.setColour(p.line);
            g.drawRoundedRectangle(area.toFloat().reduced(0.5f), 4.0f, 1.0f);
            auto rows = area.reduced(12, 6);
            const auto cells = [&](juce::Rectangle<int> row, const std::vector<Cell>& items) {
                const auto width = row.getWidth() / 4;
                for (const auto& item : items) {
                    auto cell = row.removeFromLeft(width);
                    text(g, item.label, cell.removeFromTop(13), p.muted, 10, true);
                    text(g, item.value, cell, item.alert ? p.danger : p.accent, 15, true);
                }
            };
            cells(rows.removeFromTop(36), expected);
            rows.removeFromTop(2);
            cells(rows.removeFromTop(36), measured);
            auto line = rows.removeFromBottom(20);
            const auto lamp = juce::Rectangle<float>(7, 7).withCentre({static_cast<float>(line.getX()) + 4.0f, static_cast<float>(line.getCentreY())});
            g.setColour(error ? p.danger : attention ? p.focus : p.meter);
            g.fillEllipse(lamp);
            text(g, message, line.withTrimmedLeft(16), error ? p.danger : attention ? p.focus : p.ink, 12);
        }
        std::vector<Cell> expected, measured;
        juce::String message;
        bool attention{}, error{};

    private:
        RenderPanel& host;
    };

    bool active() const { return task && task->state == WaveExportTask::State::running; }

    void changed() {
        announced = false; // The readiness message replaces the outcome of the last render.
        update();
        if (settings_changed) settings_changed();
    }

    // A name every supported platform can store, from the project and the chosen section.
    juce::String proposed_name() const {
        auto text = title;
        if (settings.range == RenderSettings::Range::section) text += " - " + juce::String::fromUTF8(settings.section.c_str());
        text = text.replaceCharacters("<>:\"/\\|?*", "---------").trim();
        while (text.startsWithChar('.')) text = text.substring(1).trim();
        while (text.endsWithChar('.')) text = text.dropLastCharacters(1).trim();
        return text.isEmpty() ? juce::String("Render") : text.substring(0, 60).trim();
    }

    static juce::String clock(double seconds) {
        const auto tenths = static_cast<juce::int64>(std::llround(seconds * 10));
        return juce::String(tenths / 600) + ":" + juce::String(tenths / 10 % 60).paddedLeft('0', 2) + "." + juce::String(tenths % 10);
    }

    // Names of the tracks that a switch affects, shortened to fit one line.
    juce::String track_list(bool TrackMix::* flag) const {
        juce::StringArray names;
        for (const auto& track : project->tracks)
            if (track.mix.*flag) names.add(juce::String::fromUTF8(track.name.c_str()));
        if (names.isEmpty()) return {};
        const auto more = names.size() - 3;
        if (more > 0) names.removeRange(3, more);
        return names.joinIntoString(", ") + (more > 0 ? " and " + juce::String(more) + " more" : juce::String());
    }

    void update() {
        if (!project) return;
        const auto light = [](Bank& bank, std::size_t chosen) {
            for (std::size_t i = 0; i < bank.size(); ++i) bank[i]->setToggleState(i == chosen, juce::dontSendNotification);
        };
        const auto& options = settings.options;
        light(range, static_cast<std::size_t>(settings.range));
        light(samples, static_cast<std::size_t>(options.samples));
        light(rate, static_cast<std::size_t>(std::ranges::find(RenderSettings::rates, static_cast<int>(settings.sample_rate)) -
                                             RenderSettings::rates.begin()));
        light(tail, static_cast<std::size_t>(std::ranges::find(tails, options.tail) - tails.begin()));
        light(existing, static_cast<std::size_t>(settings.existing));
        range[1]->setEnabled(selection.has_value());
        range[2]->setEnabled(!section_names.empty());
        sections.setEnabled(!section_names.empty());
        sections.setTextWhenNothingSelected(section_names.empty() ? "No sections in this project" : "");
        const auto section = std::ranges::find(section_names, settings.section);
        sections.setSelectedItemIndex(section == section_names.end() ? -1 : static_cast<int>(section - section_names.begin()),
                                      juce::dontSendNotification);
        dither.setToggleState(options.dither, juce::dontSendNotification);
        dither.setEnabled(options.samples != WaveSamples::float32);
        threshold.setValue(options.silence_db, juce::dontSendNotification);
        threshold.setEnabled(options.tail == WaveTail::trim);
        threshold.setAlpha(threshold.isEnabled() ? 1.0f : 0.4f);
        dither.setAlpha(dither.isEnabled() ? 1.0f : 0.4f);
        const auto soloed = track_list(&TrackMix::solo), muted = track_list(&TrackMix::mute);
        solo.setEnabled(soloed.isNotEmpty());
        solo.setToggleState(options.solo && soloed.isNotEmpty(), juce::dontSendNotification);
        // The proposal follows the range until the musician types a name.
        if (name.getText() == proposal) {
            proposal = proposed_name();
            name.setText(proposal, juce::dontSendNotification);
        }
        folder.setText(destination_folder().getFullPathName(), juce::dontSendNotification);
        folder.setTooltip(folder.getText());

        display.error = display.attention = false;
        bool ready = false;
        try {
            const auto chosen = ticks();
            const auto estimate = estimate_wave(*project, {settings.sample_rate, chosen, true}, options);
            ready = estimate.frames > 0;
            const juce::String about = estimate.may_have_tail ? (options.tail == WaveTail::trim ? "~ " : "+ ") : "";
            display.expected = {{estimate.may_have_tail && options.tail != WaveTail::trim ? "LENGTH, PLUS TAIL" : "LENGTH",
                                 about + clock(static_cast<double>(estimate.frames) / settings.sample_rate)},
                                {"FILE SIZE", about + juce::String(static_cast<double>(estimate.bytes) / 1e6, 1) + " MB"},
                                {"FORMAT", juce::String(options.samples == WaveSamples::pcm16 ? "16-bit" :
                                    options.samples == WaveSamples::pcm24 ? "24-bit" : "32-bit float") + " WAV"},
                                {"SOURCE", "Master mix"}};
            display.attention = ready && (soloed.isNotEmpty() || muted.isNotEmpty());
            display.message = !ready ? juce::String("The arrangement is empty") :
                soloed.isNotEmpty() && options.solo ? "Solo applies. The file will hold only: " + soloed :
                muted.isNotEmpty() ? "Muted, so not in the file: " + muted :
                soloed.isNotEmpty() ? juce::String("Solo is for listening. The file will hold every track") : juce::String("Ready to render");
        } catch (const std::exception& e) {
            display.expected = {{"LENGTH", "-"}, {"FILE SIZE", "-"}, {"FORMAT", "-"}, {"SOURCE", "Master mix"}};
            display.message = error_text(e);
            display.error = true;
        }

        display.measured = {{"PEAK", "-"}, {"TRUE PEAK", "-"}, {"LOUDNESS", "-"}, {"CLIPPING", "-"}};
        const bool complete = task && task->state == WaveExportTask::State::completed;
        if (complete) {
            const auto& result = task->result;
            const auto level = [](std::optional<double> value, const char* unit) {
                return value ? juce::String(*value, 1) + unit : juce::String("Silent");
            };
            const auto peak = std::max(result.left_peak, result.right_peak);
            const auto over = result.left_over_range + result.right_over_range;
            const auto clipped = result.clipped_samples();
            display.measured = {{"PEAK", level(peak > 0 ? std::optional{20 * std::log10(peak)} : std::nullopt, " dBFS"), over > 0},
                {"TRUE PEAK", level(result.true_peak_dbtp, " dBTP"), result.true_peak_dbtp.value_or(-1) > 0},
                {"LOUDNESS", level(result.loudness_lufs, " LUFS")},
                {"CLIPPING", clipped ? juce::String(static_cast<juce::int64>(clipped)) + " samples" :
                             over ? juce::String("None, over 0 dB") : juce::String("None"), clipped > 0}};
        }
        if (active()) {
            display.message = "Rendering. You can go on editing";
            display.attention = display.error = false;
        } else if (task && announced) {
            const auto file = juce::String::fromUTF8(output_name.c_str());
            if (complete) {
                const auto& result = task->result;
                display.message = "Rendered " + file + ", " + clock(static_cast<double>(result.frames) / result.sample_rate) +
                    (result.trimmed_frames >= result.sample_rate / 10
                        ? ", " + clock(static_cast<double>(result.trimmed_frames) / result.sample_rate) + " of silence removed" : juce::String()) +
                    (result.effect_tail_truncated ? ". An effect still sounded at the end, so its tail is cut" : "");
                display.attention = result.clipped_samples() > 0 || result.effect_tail_truncated;
                display.error = false;
            } else {
                display.error = task->state == WaveExportTask::State::failed;
                display.attention = !display.error;
                display.message = display.error ? juce::String(task->error) : juce::String("Cancelled. No file was written");
            }
        }
        start.setButtonText(active() ? "Cancel" : "Render");
        start.setEnabled(active() || (ready && !display_blocked && file_name().isNotEmpty()));
        progress.setVisible(active());
        if (reveal.isVisible() != complete) {
            reveal.setVisible(complete);
            resized();
        }
        display.repaint();
    }

    Theme& theme;
    ControlPanels back;
    Bank range, samples, rate, tail, existing;
    juce::ComboBox sections;
    std::vector<std::string> section_names;
    LampButton solo;
    LedToggle dither;
    juce::Slider threshold{juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow};
    juce::TextEditor name;
    juce::Label folder, dither_label, existing_label;
    juce::TextButton browse{"Choose Folder..."}, start{"Render"}, reveal{"Show in Folder"};
    double fraction{-1.0};
    juce::ProgressBar progress{fraction};
    Display display;
    juce::TooltipWindow tips{this};
    std::shared_ptr<const Project> project;
    std::optional<std::pair<Tick, Tick>> selection;
    juce::File home;
    juce::String title; // Names the proposed file.
    std::shared_ptr<WaveExportTask> task;
    std::string output_name;
    juce::String proposal;
    bool finished{}, announced{}, display_blocked{};
};

} // namespace kj::ui
