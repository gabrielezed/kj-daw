#pragma once

#include "../components/LampButton.hpp"
#include "../core/WaveExportTask.hpp"
#include "../core/Text.hpp"
#include "../inspector/DeviceControl.hpp"

#include <kj/song_versions.hpp>

#include <functional>
#include <map>
#include <optional>

namespace kj::ui {

// What the musician last chose in the Render window. Everything but the range survives a restart.
struct RenderSettings {
    enum class Range { whole, selection, section };
    enum class Existing { ask, replace, number };
    enum class Source { mix, tracks, versions };
    enum class Effects { before, after, both };
    enum class Delivery { off, lufs, peak, ceiling };
    Source source{Source::mix};
    Effects effects{Effects::after};
    // Tracks and groups switched on or off by hand, in the project with this title. The others follow the default.
    std::map<std::uint64_t, bool> chosen;
    std::map<std::uint64_t, bool> chosen_versions; // The same for variants, where zero is Original.
    juce::String chosen_in;
    Range range{Range::whole};
    std::string section;
    unsigned sample_rate{48'000};
    WaveExportOptions options{.dither = true, .tail = WaveTail::trim, .measure = true};
    Delivery delivery{Delivery::off};
    double target_lufs{-16.0}, target_peak{-1.0}, ceiling{-1.0};
    Existing existing{Existing::ask};
    juce::File folder; // Empty until the musician chooses one: the project's folder is then proposed.

    // Fold the channel and target choices into the shared export value. Level fields stay only for the active mode.
    void apply_delivery(WaveExportOptions& option) const {
        option.mono = options.mono;
        option.target_lufs.reset();
        option.target_peak.reset();
        option.true_peak_ceiling.reset();
        if (delivery == Delivery::lufs) {
            option.target_lufs = target_lufs;
            option.true_peak_ceiling = ceiling;
        } else if (delivery == Delivery::peak) {
            option.target_peak = target_peak;
            option.true_peak_ceiling = ceiling;
        } else if (delivery == Delivery::ceiling) {
            option.true_peak_ceiling = ceiling;
        }
    }
    void apply_delivery() { apply_delivery(options); }
    static WaveExportOptions without_delivery(WaveExportOptions option) {
        option.mono = false;
        option.target_lufs.reset();
        option.target_peak.reset();
        option.true_peak_ceiling.reset();
        return option;
    }

    void load(juce::PropertiesFile& store) {
        const auto rate = store.getIntValue("renderRate", 48'000);
        if (std::ranges::find(rates, rate) != rates.end()) sample_rate = static_cast<unsigned>(rate);
        try {
            WaveExportOptions stored{.dither = store.getBoolValue("renderDither", true), .measure = true};
            stored.format = parse_audio_file_format(store.getValue("renderFileFormat", "wav").toStdString());
            stored.samples = parse_wave_samples(store.getValue("renderSamples", "pcm16").toStdString());
            stored.tail = parse_wave_tail(store.getValue("renderTail", "trim").toStdString());
            stored.silence_db = store.getIntValue("renderSilenceDb", wave_silence_default_db);
            if (stored.format == AudioFileFormat::flac && stored.samples == WaveSamples::float32) stored.samples = WaveSamples::pcm24;
            if (stored.format == AudioFileFormat::ogg) {
                stored.samples = WaveSamples::pcm16;
                stored.dither = false;
                stored.quality = std::clamp(store.getIntValue("renderQuality", vorbis_quality_default),
                                            vorbis_quality_min, vorbis_quality_max);
            } else if (stored.format == AudioFileFormat::mp3) {
                stored.samples = WaveSamples::pcm16;
                stored.dither = false;
                const auto stored_kbps = static_cast<unsigned>(store.getIntValue("renderBitrateKbps", static_cast<int>(mp3_bitrate_default_kbps)));
                stored.bitrate_kbps = std::ranges::find(mp3_bitrates_kbps, stored_kbps) != mp3_bitrates_kbps.end()
                    ? stored_kbps : mp3_bitrate_default_kbps;
                if (std::ranges::find(mp3_sample_rates, sample_rate) == mp3_sample_rates.end()) sample_rate = 48'000;
            } else if (stored.samples == WaveSamples::float32) {
                stored.dither = false;
            }
            if (stored.tail == WaveTail::automatic) stored.tail = WaveTail::trim;
            stored.mono = store.getBoolValue("renderMono", false);
            delivery = static_cast<Delivery>(std::clamp(store.getIntValue("renderDelivery", 0), 0, 3));
            const auto clamp_level = [](double value, double low, double high, double fallback) {
                return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
            };
            target_lufs = clamp_level(store.getDoubleValue("renderTargetLufs", -16.0), wave_target_min_lufs, wave_target_max_lufs, -16.0);
            target_peak = clamp_level(store.getDoubleValue("renderTargetPeak", -1.0), wave_target_min_db, wave_target_max_db, -1.0);
            ceiling = clamp_level(store.getDoubleValue("renderCeiling", -1.0), wave_target_min_db, wave_target_max_db, -1.0);
            apply_delivery(stored);
            validate_wave_options(stored, true, sample_rate);
            options = stored;
        } catch (const Error&) {} // Settings of another version keep their defaults.
        existing = static_cast<Existing>(std::clamp(store.getIntValue("renderExisting", 0), 0, 2));
        source = static_cast<Source>(std::clamp(store.getIntValue("renderSource", 0), 0, 2));
        effects = static_cast<Effects>(std::clamp(store.getIntValue("renderEffects", 1), 0, 2));
        const auto path = store.getValue("renderFolder");
        if (juce::File::isAbsolutePath(path) && juce::File(path).isDirectory()) folder = juce::File(path);
    }
    void save(juce::PropertiesFile& store) const {
        const auto text = [](std::string_view value) { return juce::String(std::string(value)); };
        store.setValue("renderRate", static_cast<int>(sample_rate));
        store.setValue("renderFileFormat", text(audio_file_format_name(options.format)));
        store.setValue("renderSamples", text(wave_samples_name(options.samples)));
        store.setValue("renderQuality", options.quality.value_or(vorbis_quality_default));
        store.setValue("renderBitrateKbps", static_cast<int>(options.bitrate_kbps.value_or(mp3_bitrate_default_kbps)));
        store.setValue("renderDither", options.dither);
        store.setValue("renderTail", text(wave_tail_name(options.tail)));
        store.setValue("renderSilenceDb", options.silence_db);
        store.setValue("renderMono", options.mono);
        store.setValue("renderDelivery", static_cast<int>(delivery));
        store.setValue("renderTargetLufs", target_lufs);
        store.setValue("renderTargetPeak", target_peak);
        store.setValue("renderCeiling", ceiling);
        store.setValue("renderExisting", static_cast<int>(existing));
        store.setValue("renderSource", static_cast<int>(source));
        store.setValue("renderEffects", static_cast<int>(effects));
        store.setValue("renderFolder", folder.getFullPathName());
    }
    static constexpr std::array rates{44'100, 48'000, 88'200, 96'000};
};

// EXPORT-002 (#148): every choice of a render in one place. The panel composes the options of the public
// export and shows its estimate, progress and measurements. The workspace starts and cancels the work.
class RenderPanel final : public juce::Component {
public:
    static constexpr int panel_width = 690, panel_height = 790, tracks_width = 290;

    RenderPanel(Theme& appearance, RenderSettings initial)
        : settings(std::move(initial)), theme(appearance), back(appearance),
          solo(appearance, "SOLO ONLY", "Renders only what Solo leaves audible. Otherwise Solo is for listening and the file holds every track"),
          dither(appearance), tracks(*this), display(*this),
          last_vorbis_quality(settings.options.quality.value_or(vorbis_quality_default)),
          last_mp3_bitrate(settings.options.bitrate_kbps.value_or(mp3_bitrate_default_kbps)) {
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
        choose(source, {{"MASTER MIX", "One file with everything you hear, through the master"},
                        {"SEPARATE TRACKS", "One or two files per track in a new folder, all with the same start and length"},
                        {"VERSIONS", "One master mix for each variant that you choose, together in a new folder"}},
               [this](int index) { settings.source = static_cast<RenderSettings::Source>(index); });
        choose(effects, {{"BEFORE FX", "The instrument or audio items alone, before inserts, volume and pan"},
                         {"AFTER FX", "After the track's inserts, volume, pan and automation, before its group and the master"},
                         {"BOTH", "Two files per track"}},
               [this](int index) { settings.effects = static_cast<RenderSettings::Effects>(index); });
        choose(range, {{"WHOLE PROJECT", "From the start to the end of the arrangement"},
                       {"TIME SELECTION", "The time selected on the arrangement ruler"},
                       {"SECTION", "A named section of the arrangement"}},
               [this](int index) { settings.range = static_cast<RenderSettings::Range>(index); });
        choose(file_format, {{"WAV", "Uncompressed PCM or 32-bit float"},
                             {"FLAC", "Lossless compression, 16-bit or 24-bit"},
                             {"OGG", "OGG Vorbis lossy compression by quality"},
                             {"MP3", "Constant bitrate MP3, 44.1 or 48 kHz"}},
               [this](int index) { select_file_format(static_cast<AudioFileFormat>(index)); });
        choose(samples, {{"16-BIT", "PCM. Compact, plays everywhere"}, {"24-BIT", "PCM. More headroom for further work"},
                         {"32-BIT FLOAT", "Keeps levels above 0 dBFS without clipping"}},
               [this](int index) {
                   settings.options.samples = static_cast<WaveSamples>(index);
                   if (settings.options.samples == WaveSamples::float32) settings.options.dither = false;
               });
        choose(bitrate, {{"128k", "Constant 128 kbps MP3"}, {"192k", "Constant 192 kbps MP3"},
                         {"256k", "Constant 256 kbps MP3"}, {"320k", "Constant 320 kbps MP3"}},
               [this](int index) {
                   last_mp3_bitrate = mp3_bitrates_kbps[static_cast<std::size_t>(index)];
                   settings.options.bitrate_kbps = last_mp3_bitrate;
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
        choose(channel, {{"STEREO", "Two channels, left and right"}, {"MONO", "One channel: (left + right) / 2"}},
               [this](int index) { settings.options.mono = index == 1; });
        choose(target, {{"OFF", "No level target or ceiling"}, {"LUFS", "Integrated BS.1770 loudness target in LUFS"},
                        {"PEAK", "Sample-peak target in dBFS"}, {"CEILING", "True-peak ceiling in dBTP only"}},
               [this](int index) {
                   settings.delivery = static_cast<RenderSettings::Delivery>(index);
                   settings.apply_delivery();
               });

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
        dither.setTooltip("Adds very quiet noise that hides rounding in quiet passages. For 16-bit and 24-bit WAV and FLAC files");
        dither.onClick = [this] { settings.options.dither = dither.getToggleState(); changed(); };
        dither_label.setText("Dither", juce::dontSendNotification);
        dither_label.setJustificationType(juce::Justification::centredTop);
        dither_label.setFont(font(11.5f));
        dither_label.setBorderSize({});
        quality.setTitle("OGG Vorbis quality");
        quality.setTooltip("Higher quality uses a higher approximate bitrate");
        quality.setRange(vorbis_quality_min, vorbis_quality_max, 1);
        quality.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
        quality.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 76, 18);
        quality.setDoubleClickReturnValue(true, vorbis_quality_default);
        quality.setWantsKeyboardFocus(true);
        quality.textFromValueFunction = [](double value) {
            const int q = juce::roundToInt(value);
            return "Q" + juce::String(q) + " ~" + juce::String(static_cast<int>(vorbis_approx_kbps(q))) + "k";
        };
        quality.onValueChange = [this] {
            last_vorbis_quality = juce::roundToInt(quality.getValue());
            if (settings.options.format == AudioFileFormat::ogg) settings.options.quality = last_vorbis_quality;
            changed();
        };
        quality_label.setText("Quality", juce::dontSendNotification);
        quality_label.setJustificationType(juce::Justification::centredTop);
        quality_label.setFont(font(11.5f));
        quality_label.setBorderSize({});
        quality_info.setFont(font(12));
        quality_info.setBorderSize({});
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
        target_value.setTitle("Level target");
        target_value.setTooltip("Aim the output at this integrated loudness or sample peak with static linear gain");
        target_value.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
        target_value.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 78, 18);
        target_value.setWantsKeyboardFocus(true);
        target_value.onValueChange = [this] {
            if (settings.delivery == RenderSettings::Delivery::lufs) settings.target_lufs = target_value.getValue();
            else if (settings.delivery == RenderSettings::Delivery::peak) settings.target_peak = target_value.getValue();
            settings.apply_delivery();
            changed();
        };
        ceiling_value.setTitle("True-peak ceiling");
        ceiling_value.setTooltip("The output stays at or below this true peak; a target defaults it to -1 dBTP");
        ceiling_value.setRange(wave_target_min_db, wave_target_max_db, 0.1);
        ceiling_value.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
        ceiling_value.setTextValueSuffix(" dBTP");
        ceiling_value.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 78, 18);
        ceiling_value.setDoubleClickReturnValue(true, -1.0);
        ceiling_value.setWantsKeyboardFocus(true);
        ceiling_value.onValueChange = [this] {
            settings.ceiling = ceiling_value.getValue();
            settings.apply_delivery();
            changed();
        };
        target_label.setText("Target", juce::dontSendNotification);
        target_label.setJustificationType(juce::Justification::centredRight);
        target_label.setFont(font(12));
        target_label.setBorderSize({});
        ceiling_label.setText("True-peak ceiling", juce::dontSendNotification);
        ceiling_label.setJustificationType(juce::Justification::centredRight);
        ceiling_label.setFont(font(12));
        ceiling_label.setBorderSize({});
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
        for (auto* button : {&all, &none, &suggested}) {
            tracks.addAndMakeVisible(button);
            button->onClick = [this, button] {
                auto& chosen = versions() ? settings.chosen_versions : settings.chosen;
                chosen.clear();
                if (button != &suggested) for (const auto& row : tracks.rows) chosen[row.id] = button == &all;
                changed();
            };
        }
        none.setTooltip("Choose nothing");
        addChildComponent(tracks);
        for (auto* child : std::initializer_list<juce::Component*>{&sections, &solo, &dither, &dither_label, &quality,
                                                                   &quality_label, &quality_info, &existing_label,
                                                                   &threshold, &target_label, &target_value, &ceiling_label,
                                                                   &ceiling_value, &name, &folder, &browse})
            back.addAndMakeVisible(child);
        target_label.setVisible(false);
        target_value.setVisible(false);
        ceiling_label.setVisible(false);
        ceiling_value.setVisible(false);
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
        if (settings.chosen_in != title) {
            settings.chosen.clear();
            settings.chosen_versions.clear();
            settings.chosen_in = title;
        }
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
    bool separate() const { return settings.source == RenderSettings::Source::tracks; }
    bool versions() const { return settings.source == RenderSettings::Source::versions; }
    bool folder_of_files() const { return separate() || versions(); } // With a list of what to write.

    // Throws when no variant is chosen: an export without a list would take the suggested ones.
    std::vector<VariantId> version_choice() const {
        if (tracks.rows.empty()) throw Error(ErrorCode::invalid, "This song has no variants yet. Press + in the mixer or V to try one");
        std::vector<VariantId> chosen;
        for (const auto& row : tracks.rows) if (row.chosen) chosen.push_back({row.id});
        if (chosen.empty()) throw Error(ErrorCode::invalid, "Choose at least one version");
        return chosen;
    }

    // Throws when no track is chosen: an export without a list would take the default ones.
    TrackExportOptions track_options() const {
        TrackExportOptions options{RenderSettings::without_delivery(settings.options),
                                   settings.effects != RenderSettings::Effects::after,
                                   settings.effects != RenderSettings::Effects::before};
        for (const auto& row : tracks.rows) if (row.chosen && row.available) options.channels.push_back(row.id);
        options.wave.solo = false; // The list chooses the tracks.
        if (options.channels.empty()) throw Error(ErrorCode::invalid, "Choose at least one track with sound");
        return options;
    }

    // Throws when the chosen range does not exist in the project.
    std::optional<TickRange> ticks() const {
        if (settings.range == RenderSettings::Range::section) return section_range(*project, settings.section);
        if (settings.range == RenderSettings::Range::selection && selection) {
            if (selection->first >= playback_extent(*project))
                throw Error(ErrorCode::invalid, "The time selection starts after the end of the arrangement");
            const Tick end{std::min(selection->second.value, render_extent(*project).value)};
            if (end <= selection->first) throw Error(ErrorCode::invalid, "The time selection starts after the end of the arrangement");
            return TickRange{selection->first, end};
        }
        return std::nullopt;
    }

    void apply_theme() {
        for (auto id : {juce::Slider::textBoxOutlineColourId, juce::Slider::textBoxBackgroundColourId}) {
            threshold.setColour(id, juce::Colours::transparentBlack);
            quality.setColour(id, juce::Colours::transparentBlack);
            target_value.setColour(id, juce::Colours::transparentBlack);
            ceiling_value.setColour(id, juce::Colours::transparentBlack);
        }
        for (auto* label : {&folder, &dither_label, &quality_label, &existing_label, &target_label, &ceiling_label})
            label->setColour(juce::Label::textColourId, theme.colors.muted);
        quality_info.setColour(juce::Label::textColourId, theme.colors.ink);
        start.setColour(juce::TextButton::buttonColourId, theme.colors.accent);
        start.setColour(juce::TextButton::textColourOffId, theme.colors.well);
        progress.setColour(juce::ProgressBar::foregroundColourId, theme.colors.accent);
        progress.setColour(juce::ProgressBar::backgroundColourId, theme.colors.backdrop);
        tracks.apply_theme();
        // Boxes and fields copy their colours from the look and feel, and the panel can change theme while it is open.
        sendLookAndFeelChange();
        name.applyColourToAllText(theme.colors.ink);
        repaint();
    }

    void resized() override {
        auto area = getLocalBounds().reduced(12);
        if (folder_of_files()) tracks.setBounds(area.removeFromRight(tracks_width - gap));
        if (folder_of_files()) area.removeFromRight(gap);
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
        auto from = panel(inner.removeFromTop(74), "Source");
        for (std::size_t i = 0; i < source.size(); ++i) {
            source[i]->setBounds(from.removeFromLeft(std::array{110, 144, 98}[i]));
            from.removeFromLeft(4);
        }
        row(from.removeFromRight(3 * 88 + 8), effects, 88);
        inner.removeFromTop(gap);
        auto extent = panel(inner.removeFromTop(74), "Range");
        solo.setBounds(extent.removeFromRight(92));
        sections.setBounds(row(extent, range, 122).withTrimmedLeft(4).withTrimmedRight(8));
        inner.removeFromTop(gap);

        auto middle = inner.removeFromTop(168);
        auto format = panel(middle.removeFromLeft(384), "Format");
        middle.removeFromLeft(gap);
        row(format.removeFromTop(27), file_format, 86);
        format.removeFromTop(8);
        const auto right_slot = format.removeFromRight(76);
        format.removeFromRight(6);
        const auto lamp = right_slot.withSizeKeepingCentre(56, right_slot.getHeight()).withTrimmedTop(-4);
        dither.setBounds(lamp.withHeight(62));
        dither_label.setBounds(lamp.withTrimmedTop(63).withHeight(16));
        const auto knob = right_slot.withTrimmedTop(-4);
        quality.setBounds(knob.withHeight(68));
        quality_label.setBounds(knob.withTrimmedTop(69).withHeight(15));
        const auto sample_row = format.removeFromTop(29);
        row(sample_row, samples, 90);
        row(sample_row, bitrate, 66);
        quality_info.setBounds(sample_row);
        format.removeFromTop(8);
        row(format.removeFromTop(29), rate, 66);
        auto ending = panel(middle, "Tail");
        threshold.setBounds(ending.removeFromRight(76).withTrimmedTop(-6).withTrimmedBottom(-4));
        ending.removeFromRight(6);
        for (auto& button : tail) {
            button->setBounds(ending.removeFromTop(27));
            ending.removeFromTop(6);
        }
        inner.removeFromTop(gap);

        auto delivery = panel(inner.removeFromTop(118), "Delivery");
        auto delivery_row = delivery.removeFromTop(27);
        row(delivery_row.removeFromLeft(188), channel, 88);
        delivery_row.removeFromLeft(18);
        row(delivery_row, target, 76);
        delivery.removeFromTop(3);
        auto level_row = delivery.removeFromTop(48);
        target_label.setBounds(level_row.removeFromLeft(46));
        target_value.setBounds(level_row.removeFromLeft(82));
        level_row.removeFromLeft(22);
        ceiling_label.setBounds(level_row.removeFromLeft(132));
        ceiling_value.setBounds(level_row.removeFromLeft(82));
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

    // The tracks and groups of the project, or its variants, each with a lamp that puts it in the export.
    class Tracks final : public juce::Component, private juce::ListBoxModel {
    public:
        struct Row { std::uint64_t id; juce::String name, note; bool available, chosen; };

        explicit Tracks(RenderPanel& panel) : host(panel), back(panel.theme) {
            setTitle("Tracks to render");
            addAndMakeVisible(back);
            addAndMakeVisible(list);
            list.setTitle("Tracks and groups");
            list.setRowHeight(24);
            list.setModel(this);
        }
        ~Tracks() override { list.setModel(nullptr); }

        void refresh() {
            const auto& project = *host.project;
            setTitle(host.versions() ? "Versions to render" : "Tracks to render");
            list.setTitle(host.versions() ? "Versions" : "Tracks and groups");
            back.panels = {{getLocalBounds(), host.versions() ? "Versions" : "Tracks"}};
            back.repaint();
            if (host.versions()) return refresh_versions(project);
            const auto suggested = default_export_channels(project);
            std::map<std::uint64_t, std::string_view> silent;
            for (const auto& item : silent_channels(project)) silent[item.channel] = item.reason;
            rows.clear();
            const auto add = [&](std::uint64_t id, const std::string& name, bool group) {
                const auto by_hand = host.settings.chosen.find(id);
                const auto why = silent.find(id);
                const bool only_before = group && host.settings.effects == RenderSettings::Effects::before;
                rows.push_back({id, juce::String::fromUTF8(name.c_str()),
                                why != silent.end() ? juce::String(std::string(why->second)) : only_before ? "after FX only" : group ? "group" : "",
                                why == silent.end() && !only_before,
                                by_hand != host.settings.chosen.end() ? by_hand->second : std::ranges::find(suggested, id) != suggested.end()});
            };
            for (const auto& track : project.tracks) add(track.id.value, track.name, false);
            for (const auto& group : project.groups) add(group.id.value, group.name, true);
            list.updateContent();
            list.repaint();
        }
        void refresh_versions(const Project& project) {
            const auto all = song_versions(project);
            const auto suggested = suggested_versions(all);
            rows.clear();
            for (const auto& version : all) {
                const auto by_hand = host.settings.chosen_versions.find(version.variant.value);
                juce::String note = version.away ? "put away" : version.mix ? "whole mix" : "";
                if (host.announced && host.task && host.task->state == WaveExportTask::State::completed && host.task->versions)
                    for (const auto& file : host.task->versions->files)
                        if (file.id == version.variant.value)
                            note = file.result.loudness_lufs ? juce::String(*file.result.loudness_lufs, 1) + " LUFS" : juce::String("silent");
                rows.push_back({version.variant.value, juce::String::fromUTF8(version.name.c_str()), note, true,
                                by_hand != host.settings.chosen_versions.end() ? by_hand->second
                                    : std::ranges::find(suggested, version.variant) != suggested.end()});
            }
            list.updateContent();
            list.repaint();
        }
        void apply_theme() {
            list.setColour(juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
            repaint();
        }
        void resized() override {
            back.setBounds(getLocalBounds());
            back.panels = {{getLocalBounds(), host.versions() ? "Versions" : "Tracks"}};
            auto area = getLocalBounds().withTrimmedTop(ControlPanels::header).reduced(10, 9);
            auto buttons = area.removeFromBottom(26);
            const auto width = (buttons.getWidth() - 12) / 3;
            for (auto* button : {&host.suggested, &host.all, &host.none}) {
                button->setBounds(buttons.removeFromLeft(width));
                buttons.removeFromLeft(6);
            }
            area.removeFromBottom(8);
            list.setBounds(area);
        }
        std::vector<Row> rows;

    private:
        int getNumRows() override { return static_cast<int>(rows.size()); }
        void paintListBoxItem(int index, juce::Graphics& g, int width, int height, bool selected) override {
            if (index < 0 || index >= getNumRows()) return;
            const auto& row = rows[static_cast<std::size_t>(index)];
            const auto& p = host.theme.colors;
            if (selected && list.hasKeyboardFocus(true)) {
                g.setColour(p.focus.withAlpha(0.2f));
                g.fillRoundedRectangle(0, 1, static_cast<float>(width), static_cast<float>(height) - 2, 3);
            }
            const bool lit = row.chosen && row.available;
            const auto lamp = juce::Rectangle<float>(9, 9).withCentre({12, static_cast<float>(height) / 2});
            if (lit) {
                g.setColour(p.accent.withAlpha(0.3f));
                g.fillEllipse(lamp.expanded(3));
            }
            g.setColour(lit ? p.accent.brighter(0.3f) : p.backdrop);
            g.fillEllipse(lamp);
            g.setColour(p.line);
            g.drawEllipse(lamp, 1);
            const auto faint = p.muted.withAlpha(0.6f);
            auto area = juce::Rectangle<int>(width, height).withTrimmedLeft(26).withTrimmedRight(6);
            text(g, juce::String(index + 1).paddedLeft('0', 2), area.removeFromLeft(26), row.available ? p.muted : faint, 11);
            if (row.note.isNotEmpty()) text(g, row.note, area.removeFromRight(82), row.available ? p.muted : faint, 11, false, juce::Justification::centredRight);
            text(g, row.name, area, row.available ? p.ink : faint, 13);
        }
        juce::String getNameForRow(int index) override {
            if (index < 0 || index >= getNumRows()) return {};
            const auto& row = rows[static_cast<std::size_t>(index)];
            return row.name + (row.note.isNotEmpty() ? ", " + row.note : juce::String()) + (row.chosen && row.available ? ", chosen" : ", not chosen");
        }
        void listBoxItemClicked(int index, const juce::MouseEvent&) override { toggle(index); }
        void returnKeyPressed(int index) override { toggle(index); }
        void toggle(int index) {
            if (index < 0 || index >= getNumRows() || !rows[static_cast<std::size_t>(index)].available) return;
            const auto& row = rows[static_cast<std::size_t>(index)];
            (host.versions() ? host.settings.chosen_versions : host.settings.chosen)[row.id] = !row.chosen;
            host.changed();
        }

        RenderPanel& host;
        ControlPanels back;
        juce::ListBox list;
    };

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
        if (separate()) text += " - Tracks";
        if (versions()) text += " - Versions";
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

    void select_file_format(AudioFileFormat chosen) {
        auto& opt = settings.options;
        opt.format = chosen;
        if (chosen == AudioFileFormat::ogg) {
            opt.samples = WaveSamples::pcm16;
            opt.dither = false;
            opt.quality = last_vorbis_quality;
            opt.bitrate_kbps.reset();
        } else if (chosen == AudioFileFormat::mp3) {
            opt.samples = WaveSamples::pcm16;
            opt.dither = false;
            opt.quality.reset();
            opt.bitrate_kbps = last_mp3_bitrate;
            if (std::ranges::find(mp3_sample_rates, settings.sample_rate) == mp3_sample_rates.end())
                settings.sample_rate = 48'000;
        } else {
            opt.quality.reset();
            opt.bitrate_kbps.reset();
            if (chosen == AudioFileFormat::flac && opt.samples == WaveSamples::float32)
                opt.samples = WaveSamples::pcm24;
        }
    }

    void update() {
        if (!project) return;
        const auto light = [](Bank& bank, std::size_t chosen) {
            for (std::size_t i = 0; i < bank.size(); ++i) bank[i]->setToggleState(i == chosen, juce::dontSendNotification);
        };
        const auto& options = settings.options;
        const bool is_wav = options.format == AudioFileFormat::wav;
        const bool is_ogg = options.format == AudioFileFormat::ogg;
        const bool is_mp3 = options.format == AudioFileFormat::mp3;
        const bool is_pcm = !is_ogg && !is_mp3;
        light(source, static_cast<std::size_t>(settings.source));
        light(effects, static_cast<std::size_t>(settings.effects));
        for (auto& button : effects) button->setVisible(separate());
        light(range, static_cast<std::size_t>(settings.range));
        light(file_format, static_cast<std::size_t>(options.format));
        light(samples, static_cast<std::size_t>(options.samples));
        samples[0]->setVisible(is_pcm);
        samples[1]->setVisible(is_pcm);
        samples[2]->setVisible(is_wav);
        const auto mp3_kbps = options.bitrate_kbps.value_or(last_mp3_bitrate);
        const auto kbps_it = std::ranges::find(mp3_bitrates_kbps, mp3_kbps);
        light(bitrate, static_cast<std::size_t>(kbps_it == mp3_bitrates_kbps.end() ? 1 : kbps_it - mp3_bitrates_kbps.begin()));
        for (auto& button : bitrate) button->setVisible(is_mp3);
        light(rate, static_cast<std::size_t>(std::ranges::find(RenderSettings::rates, static_cast<int>(settings.sample_rate)) -
                                             RenderSettings::rates.begin()));
        rate[2]->setVisible(!is_mp3);
        rate[3]->setVisible(!is_mp3);
        light(tail, static_cast<std::size_t>(std::ranges::find(tails, options.tail) - tails.begin()));
        const bool delivery_enabled = !folder_of_files();
        light(channel, options.mono ? 1 : 0);
        light(target, static_cast<std::size_t>(settings.delivery));
        for (auto& button : channel) {
            button->setEnabled(delivery_enabled);
            button->setAlpha(delivery_enabled ? 1.0f : 0.4f);
        }
        for (auto& button : target) {
            button->setEnabled(delivery_enabled);
            button->setAlpha(delivery_enabled ? 1.0f : 0.4f);
        }
        const bool lufs_target = settings.delivery == RenderSettings::Delivery::lufs;
        const bool peak_target = settings.delivery == RenderSettings::Delivery::peak;
        const bool ceiling_only = settings.delivery == RenderSettings::Delivery::ceiling;
        const bool show_target = lufs_target || peak_target;
        const bool show_ceiling = show_target || ceiling_only;
        target_value.setVisible(show_target);
        target_label.setVisible(show_target);
        ceiling_value.setVisible(show_ceiling);
        ceiling_label.setVisible(show_ceiling);
        if (show_target) {
            target_value.setRange(lufs_target ? wave_target_min_lufs : wave_target_min_db,
                                  lufs_target ? wave_target_max_lufs : wave_target_max_db, 0.1);
            target_value.setTextValueSuffix(lufs_target ? " LUFS" : " dBFS");
            target_value.setDoubleClickReturnValue(true, lufs_target ? -16.0 : -1.0);
            target_value.setValue(lufs_target ? settings.target_lufs : settings.target_peak, juce::dontSendNotification);
            target_value.setEnabled(delivery_enabled);
            target_value.setAlpha(delivery_enabled ? 1.0f : 0.4f);
            target_label.setAlpha(delivery_enabled ? 1.0f : 0.4f);
        }
        if (show_ceiling) {
            ceiling_value.setValue(settings.ceiling, juce::dontSendNotification);
            ceiling_value.setEnabled(delivery_enabled);
            ceiling_value.setAlpha(delivery_enabled ? 1.0f : 0.4f);
            ceiling_label.setAlpha(delivery_enabled ? 1.0f : 0.4f);
        }
        // A folder of files never joins or replaces another one, so it always gets a free name.
        light(existing, static_cast<std::size_t>(folder_of_files() ? RenderSettings::Existing::number : settings.existing));
        for (auto& button : existing) button->setEnabled(!folder_of_files());
        existing_label.setText(folder_of_files() ? "If the folder exists" : "If the file exists", juce::dontSendNotification);
        name.setTitle(folder_of_files() ? "Folder name" : "File name");
        if (folder_of_files()) tracks.refresh();
        tracks.setVisible(folder_of_files());
        all.setTooltip(versions() ? "Choose every variant" : "Choose every track and group");
        suggested.setTooltip(versions() ? "The variants of the whole mix that are not put away. Without two of them, every variant"
            : "Every track, and the groups that only receive sends, such as a shared reverb. These add up to the mix when no other group and no master effect changes the sound");
        if (const auto width = panel_width + (folder_of_files() ? tracks_width : 0); getWidth() && getWidth() != width) setSize(width, panel_height);
        range[1]->setEnabled(selection.has_value());
        range[2]->setEnabled(!section_names.empty());
        sections.setEnabled(!section_names.empty());
        sections.setTextWhenNothingSelected(section_names.empty() ? "No sections in this project" : "");
        const auto section = std::ranges::find(section_names, settings.section);
        sections.setSelectedItemIndex(section == section_names.end() ? -1 : static_cast<int>(section - section_names.begin()),
                                      juce::dontSendNotification);
        dither.setVisible(is_pcm);
        dither_label.setVisible(is_pcm);
        dither.setToggleState(options.dither && is_pcm, juce::dontSendNotification);
        dither.setEnabled(is_pcm && options.samples != WaveSamples::float32);
        dither.setAlpha(dither.isEnabled() ? 1.0f : 0.4f);
        const int vorbis_q = options.quality.value_or(last_vorbis_quality);
        quality.setVisible(is_ogg);
        quality_label.setVisible(is_ogg);
        quality_info.setVisible(is_ogg);
        quality.setValue(vorbis_q, juce::dontSendNotification);
        quality_info.setText("OGG Vorbis VBR (~" + juce::String(static_cast<int>(vorbis_approx_kbps(vorbis_q))) + " kbps)",
                             juce::dontSendNotification);
        threshold.setValue(options.silence_db, juce::dontSendNotification);
        threshold.setEnabled(options.tail == WaveTail::trim);
        threshold.setAlpha(threshold.isEnabled() ? 1.0f : 0.4f);
        const auto soloed = track_list(&TrackMix::solo), muted = track_list(&TrackMix::mute);
        solo.setEnabled(soloed.isNotEmpty() && !separate());
        solo.setToggleState(options.solo && soloed.isNotEmpty() && !separate(), juce::dontSendNotification);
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
            const auto estimate_options = folder_of_files() ? RenderSettings::without_delivery(options) : options;
            const auto estimate = estimate_wave(*project, {settings.sample_rate, chosen, true}, estimate_options);
            ready = estimate.frames > 0;
            const juce::String about = estimate.may_have_tail ? (options.tail == WaveTail::trim ? "~ " : "+ ") : "";
            const juce::String size_about = (estimate.size_estimated || (estimate.may_have_tail && options.tail == WaveTail::trim))
                ? "~ " : estimate.may_have_tail ? "+ " : "";
            const juce::String format_summary = is_ogg
                ? "OGG ~" + juce::String(static_cast<int>(vorbis_approx_kbps(vorbis_q))) + " kbps"
                : is_mp3 ? "MP3 " + juce::String(static_cast<int>(mp3_kbps)) + " kbps"
                : juce::String(options.samples == WaveSamples::pcm16 ? "16-bit" :
                               options.samples == WaveSamples::pcm24 ? "24-bit" : "32-bit float") +
                  (options.format == AudioFileFormat::flac ? " FLAC" : " WAV") +
                  (!folder_of_files() && options.mono ? " mono" : "");
            display.expected = {{estimate.may_have_tail && options.tail != WaveTail::trim ? "LENGTH, PLUS TAIL" : "LENGTH",
                                 about + clock(static_cast<double>(estimate.frames) / settings.sample_rate)},
                                {"FILE SIZE", size_about + juce::String(static_cast<double>(estimate.bytes) / 1e6, 1) + " MB"},
                                {"FORMAT", format_summary},
                                {"SOURCE", "Master mix"}};
            if (ready && separate()) {
                const auto chosen_tracks = track_options();
                const auto plan = plan_track_export(*project, chosen_tracks);
                const auto files = plan.files.size();
                display.expected[1].value = size_about + juce::String(static_cast<double>(estimate.bytes * files) / 1e6, 1) + " MB";
                display.expected[3].value = juce::String(static_cast<int>(files)) + (files == 1 ? " file" : " files");
                display.attention = muted.isNotEmpty();
                display.message = muted.isNotEmpty() ? "Muted, so without a file: " + muted :
                    !chosen_tracks.after ? juce::String("Ready to render") :
                    plan.adds_up_to_mix ? juce::String("Ready to render. Together the files after effects give the mix") :
                                          juce::String("Ready to render. The files after effects do not add up to the mix");
            } else {
                display.attention = ready && (soloed.isNotEmpty() || muted.isNotEmpty());
                display.message = !ready ? juce::String("The arrangement is empty") :
                    soloed.isNotEmpty() && options.solo ? "Solo applies. The file will hold only: " + soloed :
                    muted.isNotEmpty() ? "Muted, so not in the file: " + muted :
                    soloed.isNotEmpty() ? juce::String("Solo is for listening. The file will hold every track") : juce::String("Ready to render");
            }
            if (ready && versions()) {
                const auto files = version_choice().size();
                display.expected[1].value = size_about + juce::String(static_cast<double>(estimate.bytes * files) / 1e6, 1) + " MB";
                display.expected[3].value = juce::String(static_cast<int>(files)) + (files == 1 ? " file" : " files");
                if (!display.attention) display.message = "Ready to render. What plays now stays as it is";
            }
            if (ready) {
                const auto ids = separate() ? track_options().channels : std::vector<std::uint64_t>{};
                const auto omitted = external_midi_warnings(*project, options.solo, {}, ids);
                if (!omitted.empty()) {
                    display.attention = true;
                    display.message = "External MIDI missing. Record to audio, then mute: ";
                    for (const auto& item : omitted) display.message += juce::String(item.name) + " ";
                }
            }
        } catch (const std::exception& e) {
            display.expected = {{"LENGTH", "-"}, {"FILE SIZE", "-"}, {"FORMAT", "-"}, {"SOURCE", folder_of_files() ? "No files" : "Master mix"}};
            ready = false;
            display.message = error_text(e);
            display.error = true;
        }

        display.measured = {{"PEAK", "-"}, {"TRUE PEAK", "-"}, {"LOUDNESS", "-"}, {"CLIPPING", "-"}};
        const bool complete = task && task->state == WaveExportTask::State::completed;
        if (complete && task->tracks) {
            const auto& result = *task->tracks;
            const auto loudest = std::ranges::max(result.plan.files, {}, &TrackExportFile::peak);
            const auto clipped = result.clipped_samples();
            display.measured = {{"FILES", juce::String(static_cast<int>(result.plan.files.size()))},
                {"HIGHEST PEAK", loudest.peak > 0 ? juce::String(20 * std::log10(loudest.peak), 1) + " dBFS" : juce::String("Silent"), loudest.peak > 1},
                {"CLIPPING", clipped ? juce::String(static_cast<juce::int64>(clipped)) + " samples" : juce::String("None"), clipped > 0},
                {"TOGETHER", !result.options.after ? "-" : result.plan.adds_up_to_mix ? "Equal the mix" : "Not the mix"}};
        } else if (complete && task->versions) {
            const auto& result = *task->versions;
            double peak = 0;
            std::optional<double> quietest, loudest;
            for (const auto& file : result.files) {
                peak = std::max({peak, file.result.left_peak, file.result.right_peak});
                if (!file.result.loudness_lufs) continue;
                quietest = std::min(quietest.value_or(*file.result.loudness_lufs), *file.result.loudness_lufs);
                loudest = std::max(loudest.value_or(*file.result.loudness_lufs), *file.result.loudness_lufs);
            }
            const auto clipped = result.clipped_samples();
            display.measured = {{"FILES", juce::String(static_cast<int>(result.files.size()))},
                {"HIGHEST PEAK", peak > 0 ? juce::String(20 * std::log10(peak), 1) + " dBFS" : juce::String("Silent"), peak > 1},
                {"LOUDNESS, LUFS", !loudest ? juce::String("Silent") : *loudest - *quietest < 0.05 ? juce::String(*loudest, 1)
                                                               : juce::String(*quietest, 1) + " to " + juce::String(*loudest, 1)},
                {"CLIPPING", clipped ? juce::String(static_cast<juce::int64>(clipped)) + " samples" : juce::String("None"), clipped > 0}};
        } else if (complete) {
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
            if (complete && task->tracks) {
                const auto& result = *task->tracks;
                display.message = "Rendered " + juce::String(static_cast<int>(result.plan.files.size())) + " files in " + file + ", " +
                    clock(static_cast<double>(result.frames) / result.sample_rate) + " each" +
                    (result.clipped_samples() ? ". 32-bit float WAV avoids the clipping" :
                     result.effect_tail_truncated ? ". An effect still sounded at the end, so its tail is cut" : "");
                display.attention = result.clipped_samples() > 0 || result.effect_tail_truncated;
                display.error = false;
            } else if (complete && task->versions) {
                const auto& result = *task->versions;
                display.message = "Rendered " + juce::String(static_cast<int>(result.files.size())) + " versions in " + file +
                    (result.clipped_samples() ? ". 32-bit float WAV avoids the clipping" :
                     result.effect_tail_truncated() ? ". An effect still sounded at the end, so its tail is cut" : "");
                display.attention = result.clipped_samples() > 0 || result.effect_tail_truncated();
                display.error = false;
            } else if (complete) {
                const auto& result = task->result;
                display.message = "Rendered " + file + ", " + clock(static_cast<double>(result.frames) / result.sample_rate) +
                    (result.trimmed_frames >= result.sample_rate / 10
                        ? ", " + clock(static_cast<double>(result.trimmed_frames) / result.sample_rate) + " of silence removed" : juce::String()) +
                    (result.gain_db != 0.0 ? ", gain " + juce::String(result.gain_db, 2) + " dB" : juce::String()) +
                    (result.target_capped ? ", capped by the true-peak ceiling" : juce::String()) +
                    (result.effect_tail_truncated ? ". An effect still sounded at the end, so its tail is cut" : "");
                display.attention = result.clipped_samples() > 0 || result.effect_tail_truncated || result.target_capped;
                display.error = false;
            } else {
                display.error = task->state == WaveExportTask::State::failed;
                display.attention = !display.error;
                display.message = display.error ? juce::String(task->error) : juce::String("Cancelled. Nothing was written");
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
    Bank source, effects, range, file_format, samples, bitrate, rate, tail, existing, channel, target;
    juce::ComboBox sections;
    std::vector<std::string> section_names;
    LampButton solo;
    LedToggle dither;
    juce::Slider quality{juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow};
    juce::Slider threshold{juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow};
    juce::Slider target_value{juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow};
    juce::Slider ceiling_value{juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow};
    juce::TextEditor name;
    juce::Label folder, dither_label, quality_label, quality_info, existing_label, target_label, ceiling_label;
    juce::TextButton browse{"Choose Folder..."}, start{"Render"}, reveal{"Show in Folder"};
    double fraction{-1.0};
    juce::ProgressBar progress{fraction};
    juce::TextButton suggested{"Suggested"}, all{"All"}, none{"None"};
    Tracks tracks;
    Display display;
    juce::TooltipWindow tips{this};
    std::shared_ptr<const Project> project;
    std::optional<std::pair<Tick, Tick>> selection;
    juce::File home;
    juce::String title; // Names the proposed file.
    std::shared_ptr<WaveExportTask> task;
    std::string output_name;
    juce::String proposal;
    int last_vorbis_quality{vorbis_quality_default};
    unsigned last_mp3_bitrate{mp3_bitrate_default_kbps};
    bool finished{}, announced{}, display_blocked{};
};

} // namespace kj::ui
