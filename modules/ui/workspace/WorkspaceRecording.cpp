#include "Workspace.hpp"
#include "AudioImport.hpp"
#include "../core/Preferences.hpp"

#include <kj/midi_edit.hpp>
#include <algorithm>

namespace kj::ui {
namespace {

constexpr std::size_t most_recovered = 16; // As many files as one import takes.

juce::String seconds(std::uint64_t frames, unsigned rate) {
    return juce::String(static_cast<double>(frames) / std::max(1u, rate), 1) + " s";
}

// "Vocals take 3", counted over the recordings that the project already holds.
std::string take_name(const Project& project, const std::string& track, std::size_t already) {
    auto stem = track + " take ";
    if (!valid_name(stem + "0000")) stem = "Take ";
    auto number = already + 1;
    for (const auto& asset : project.assets) {
        if (!asset.name.starts_with(stem)) continue;
        const auto value = juce::String(asset.name.substr(stem.size())).getIntValue();
        if (value > 0) number = std::max(number, already + 1 + static_cast<std::size_t>(value));
    }
    return stem + std::to_string(number);
}

// Splits and mutes what lies between two places on a track, and never removes it. With `edge` milliseconds the cut ends of its
// neighbours fade, so that nothing clicks where a take takes over.
void clear_range(const WorkspaceState& state, std::span<const std::size_t> rows, Tick from, Tick to, unsigned edge, std::vector<Command>& edits) {
    const auto& project = *state.view.project;
    const auto base = state.view.revision;
    for (const auto row : rows)
        for (const auto& region : project.tracks[row].regions) {
            const auto end = region_end(project, region);
            if (region.muted || region.start >= to || end <= from) continue;
            for (const auto at : {to, from})
                if (region.start < at && at < end) edits.emplace_back(SplitAudioRegion{region.id, at});
        }
    const auto pieces = edits.empty() ? state.view.project
                                      : state.preview(edits, base, std::numeric_limits<std::size_t>::max()).state.project;
    for (const auto row : rows) {
        const auto& earlier = project.tracks[row].regions;
        for (const auto& region : pieces->tracks[row].regions) {
            if (region.muted) continue;
            if (region.start >= from && region.start < to) {
                edits.emplace_back(SetRegionProperties{region.id, region.gain, true, region.reversed, region.colour});
                continue;
            }
            const auto before = std::ranges::find(earlier, region.id, &AudioRegion::id);
            const bool cut_end = before != earlier.end() && before->frames != region.frames, cut_start = before == earlier.end();
            if (!edge || (!cut_end && !cut_start)) continue;
            const auto short_fade = std::uint64_t{find_asset(*pieces, region.asset)->metadata.rate} * edge / 1000;
            const auto room = played_frames(region) - region.fade_in - region.fade_out;
            edits.emplace_back(SetRegionFades{region.id, region.fade_in + (cut_start ? std::min(room, short_fade) : 0),
                                              region.fade_out + (cut_end ? std::min(room, short_fade) : 0)});
        }
    }
}

constexpr unsigned edge_milliseconds = 1; // Short enough to leave an attack on the first beat alone.

} // namespace

void Workspace::toggle_midi() {
    if (transport.midi_pass()) { transport.pause(); return; }
    if (state.opening || transport.recording() || pending_midi) return;
    roll.set_recording(false);
    midi_base = state.view.revision;
    transport.record_midi(state.view.project, state.selection.track);
    report(replace_input ? "MIDI - Replace the recorded range. Space stops." : "MIDI - Add notes. Space stops.", false);
    timerCallback();
}

void Workspace::finish_midi(bool recover) {
    if (!recover) {
        if (pending_midi) return;
        pending_midi = transport.finished_midi();
    }
    if (!pending_midi) return;
    repaint(status.getBounds());
    const auto& pass = *pending_midi;
    try {
        const auto take = kj::finish_midi(pass.capture, pass.timing, pass.start, pass.length);
        if (take.notes.empty() && take.controls.empty()) {
            pending_midi.reset();
            report("No MIDI recorded. Play after the count on a track with an instrument or MIDI output.");
            return;
        }
        const auto destination = recover ? MidiDestination{state.selection.track, pass.start, {}, false, true}
                                         : MidiDestination{pass.track, pass.start, pass.pattern, replace_input};
        const auto edit = midi_edit(*state.view.project, destination, take);
        if (take.notes.size() == edit.skipped_notes && take.controls.size() && edit.skipped_points &&
            std::ranges::all_of(edit.commands, [](const auto& command) { return !std::holds_alternative<SetSourceControl>(command); }))
            throw Error(ErrorCode::limit, "No room for MIDI control points");
        state.commit(edit.commands, recover ? state.view.revision : midi_base, max_bulk_notes);
        pending_midi.reset();
        const auto count = static_cast<int>(take.notes.size() - edit.skipped_notes);
        auto message = "MIDI recorded - " + juce::String(count) + " notes";
        if (take.limited) message += " - Capture full, stopped early";
        if (edit.skipped_notes || edit.skipped_points)
            message += " - Limit reached, omitted " + juce::String(static_cast<int>(edit.skipped_notes)) + " notes and " +
                       juce::String(static_cast<int>(edit.skipped_points)) + " control points";
        report(message, take.limited || edit.skipped_notes || edit.skipped_points);
    } catch (const std::exception& error) {
        report("Take kept. Audio > Recover MIDI as New Clip. " + error_text(error));
    }
}

// A rolling note strip in the status bar works even before a first clip exists.
void Workspace::paintOverChildren(juce::Graphics& g) {
    const auto* pass = transport.midi_pass();
    if (!pass || !pass->started || transport.counting()) return;
    auto strip = status.getBounds().reduced(1, 2);
    strip.removeFromLeft(strip.getWidth() * 2 / 3);
    g.setColour(theme.colors.well);
    g.fillRect(strip);
    const auto end = pass->capture.end.load();
    const auto window = std::max(1u, transport.output_rate() * 4);
    const auto x = [&](std::uint64_t frame) {
        return strip.getRight() - static_cast<int>(std::min<std::uint64_t>(window, end - std::min(frame, end)) *
                                                   static_cast<unsigned>(strip.getWidth()) / window);
    };
    g.setColour(theme.colors.danger);
    auto events = pass->capture.events();
    std::map<std::uint64_t, std::uint64_t> releases;
    for (auto i = events.size(); i > 0; --i) {
        const auto& key = events[i - 1];
        if (key.kind != ProcessorEventKind::note) continue;
        if (!key.on) {
            releases[key.token] = key.frame;
            continue;
        }
        const auto off = releases.find(key.token);
        const auto until = off == releases.end() ? end : off->second;
        if (off != releases.end()) releases.erase(off);
        if (until + window <= end) continue;
        const auto y = strip.getCentreY() + (60 - static_cast<int>(key.pitch)) / 2;
        g.fillRect(x(key.frame), std::clamp(y, strip.getY(), strip.getBottom() - 2), std::max(2, x(until) - x(key.frame)), 2);
    }
}

void Workspace::toggle_recording() {
    if (state.opening) return;
    if (transport.recording()) {
        transport.pause();
        timerCallback();
        return;
    }
    stop_comparing();
    if (recordings_folder.empty()) throw Error(ErrorCode::io, "This computer names no folder for recordings");
    if (!recordings) recordings = std::make_unique<RecordingStore>(recordings_folder);
    // A take that waits for its file must not hold the next one back, so the names never repeat.
    const auto stem = "take-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + "-" + juce::String(++take_number);
    RecordingPlan plan{transport.recording_mode};
    if (plan.mode != RecordingMode::free) {
        if (!arrangement.time_selection)
            throw Error(ErrorCode::invalid, juce::String("Drag on the ruler to select ").toStdString() +
                        (plan.mode == RecordingMode::loop ? "what to repeat" : "where to punch in and out"));
        std::tie(plan.from, plan.to) = *arrangement.time_selection;
        std::vector<std::size_t> rows;
        const auto& tracks = state.view.project->tracks;
        for (std::size_t row = 0; row < tracks.size(); ++row)
            if (tracks[row].input.first && tracks[row].input.armed) rows.push_back(row);
        std::vector<Command> edits;
        clear_range(state, rows, plan.from, plan.to, edge_milliseconds, edits);
        if (!edits.empty()) plan.heard = state.preview(edits, state.view.revision, std::numeric_limits<std::size_t>::max()).state.project;
    }
    const auto mode = plan.mode;
    transport.record(state.view.project, recordings->folder(), stem.toStdString(), std::move(plan));
    report(mode == RecordingMode::loop ? "Recording in a loop. Every pass becomes a take. Press R to stop"
           : mode == RecordingMode::punch ? "Punch recording. It stops by itself after the selection" : "Recording. Press R to stop", false);
    timerCallback();
}

void Workspace::set_recording_mode(RecordingMode mode) {
    if (transport.recording()) return;
    transport.recording_mode = transport.recording_mode == mode ? RecordingMode::free : mode;
    if (transport.recording_mode != RecordingMode::free && !arrangement.time_selection)
        report(mode == RecordingMode::loop ? "Loop recording is on. Drag on the ruler to select what to repeat"
                                           : "Punch is on. Drag on the ruler to select where to punch in and out", false);
    timerCallback();
}

void Workspace::set_metronome(bool value) {
    transport.metronome = value;
    if (preferences) preferences->setValue("metronome", value);
    timerCallback();
}

void Workspace::arm_track(TrackId id, bool list, juce::Component& at) {
    const auto track = std::ranges::find(state.view.project->tracks, id, &Track::id);
    if (track == state.view.project->tracks.end() || state.opening) return;
    if (list || !track->input.first) { choose_input(id, at); return; }
    auto input = track->input;
    input.armed = !input.armed;
    set_input(id, input);
}

void Workspace::set_input(TrackId id, const TrackInput& input) {
    try { state.commit({Command{SetTrackInput{id, input}}}); }
    catch (const std::exception& error) { report(error_text(error)); return; }
    // The device opens its inputs now, so that the level shows and monitoring starts before the first take.
    if ((input.armed || input.monitor) && !transport.open_inputs()) report("The audio input did not open: " + transport.error());
    timerCallback();
}

void Workspace::choose_input(TrackId id, juce::Component& at) {
    if (!transport.recording() && !transport.open_inputs()) report("The audio input did not open: " + transport.error());
    const auto& project = *state.view.project;
    const auto track = std::ranges::find(project.tracks, id, &Track::id);
    if (track == project.tracks.end()) return;
    const auto current = track->input;
    const auto names = transport.input_names();
    const auto count = static_cast<int>(transport.input_count());
    const auto name = [&](int index) {
        const auto number = juce::String(index + 1);
        return names[index].isEmpty() || names[index] == number ? "Input " + number : number + "  " + names[index];
    };
    const auto offer = [&](juce::PopupMenu& choices, const juce::String& text, int first, unsigned channels) {
        auto next = current;
        // The first input that a track gets also arms it, because that is what the button was pressed for.
        if (!current.first) next.armed = true;
        next.first = static_cast<unsigned>(first + 1);
        next.channels = channels;
        choices.addItem(text, true, current.first == next.first && current.channels == channels, [this, id, next] { set_input(id, next); });
    };
    juce::PopupMenu choices;
    choices.addSectionHeader("Input of " + juce::String::fromUTF8(track->name.c_str()));
    if (!count) choices.addItem("No audio input is open", false, false, [] {});
    for (int i = 0; i < count; ++i) offer(choices, name(i), i, 1);
    if (count > 1) {
        juce::PopupMenu pairs;
        for (int i = 0; i + 1 < count; i += 2) offer(pairs, name(i) + "  +  " + name(i + 1), i, 2);
        choices.addSubMenu("Stereo Pair", pairs, true, nullptr, current.first && current.channels == 2);
    }
    choices.addSeparator();
    choices.addItem("Monitor Through Effects", current.first != 0, current.monitor, [this, id, current] {
        auto next = current;
        next.monitor = !next.monitor;
        set_input(id, next);
    });
    choices.addItem("No Input", current.first != 0, false, [this, id] { set_input(id, {}); });
    choices.addSeparator();
    choices.addItem("Audio Settings...", [this] { dispatch(devices); });
    choices.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(at).withDeletionCheck(*this));
}

void Workspace::set_recordings(std::filesystem::path folder) {
    if (folder.empty()) return;
    recordings_folder = std::move(folder);
    // Takes are written while KJ runs and leave with a clean end. A folder that never existed holds none.
    std::error_code missing;
    if (!std::filesystem::exists(recordings_folder, missing)) return;
    try { recordings = std::make_unique<RecordingStore>(recordings_folder); }
    catch (const std::exception& error) { report("Recordings: " + error_text(error)); }
}

void Workspace::tick_recording() {
    finish_midi();
    if (transport.midi_pass()) repaint(status.getBounds());
    load_input_timing();
    if (auto take = transport.finished_take()) pending_takes.push_back({std::move(*take), state.generation});
    if (transport.take_disk_misses()) report("The disk was too slow for a recording that plays from it, so part of it was silent");
    if (transport.recording_failure.isNotEmpty())
        report("Recording did not start: " + std::exchange(transport.recording_failure, {}));
    if (const auto result = transport.probe_result()) {
        if (result->latency && result->latency->spread <= 2.0) {
            transport.measured_round_trip = std::llround(result->latency->frames);
            transport.probe_message = "Measured " + juce::String(*transport.measured_round_trip) + " frames. KJ uses this value now";
            store_input_timing();
        } else {
            transport.probe_message = result->latency ? juce::String("The delay changed between the bursts, so nothing was stored. Try a larger buffer")
                                                      : result->failure;
        }
        report(transport.probe_message, !result->latency);
    }
    if (take_job.joinable() && take_read.load()) {
        take_job.join();
        auto take = std::move(pending_takes.front());
        pending_takes.pop_front();
        commit_take(take);
    }
    if (!take_job.joinable() && !pending_takes.empty()) start_take_job();
    // A saved project holds the audio itself.
    if (!kept_takes.empty() && !state.dirty() && state.writer()) {
        std::erase_if(kept_takes, [this](const auto& kept) {
            if (kept.generation != state.generation || !find_asset(*state.view.project, kept.asset)) return false;
            std::error_code ignored;
            std::filesystem::remove(kept.file, ignored);
            return true;
        });
    }
    offer_recovered_takes();

    const auto phase = transport.recording_state();
    const bool active = phase != Transport::RecordingState::idle;
    take_button.setToggleState(active, juce::dontSendNotification);
    take_button.setTitle(active ? "Stop recording" : "Record armed tracks");
    take_button.setTooltip(take_button.getTitle() + "  (R)");
    click_button.setToggleState(transport.metronome.load(), juce::dontSendNotification);
    const auto scope = transport.recording_plan();
    punch_button.setToggleState(transport.recording_mode == RecordingMode::punch, juce::dontSendNotification);
    loop_button.setToggleState(transport.recording_mode == RecordingMode::loop, juce::dontSendNotification);
    punch_button.setEnabled(!active);
    loop_button.setEnabled(!active);
    if (arrangement.record_range != (transport.recording_mode != RecordingMode::free)) {
        arrangement.record_range = transport.recording_mode != RecordingMode::free;
        arrangement.repaint();
    }
    arrangement.take_end = scope.mode == RecordingMode::free ? std::nullopt : std::optional(scope.to);
    auto start = !transport.midi_pass() && !transport.counting() && phase == Transport::RecordingState::recording ? std::optional(transport.recording_origin()) : std::nullopt;
    if (start && scope.mode == RecordingMode::punch) start = scope.from;
    if (arrangement.take_start != start) {
        arrangement.take_start = start;
        arrangement.repaint();
    }
    if (transport.input_count()) arrangement.refresh_inputs();
}

void Workspace::start_take_job() {
    take_read = false;
    // Entries of a deque stay where they are while others are added behind them.
    take_job = std::jthread([this, &work = pending_takes.front()] {
        for (const auto& [source, file] : work.take.takes) {
            work.contents.emplace_back();
            if (!work.take.frames) continue;
            try { work.contents.back() = audio_import::read(file).content; }
            catch (const std::exception& error) { work.failure = error_text(error); }
        }
        take_read = true;
    });
}

void Workspace::commit_take(PendingTake& work) {
    const auto& take = work.take;
    const auto keep = [&](const juce::String& reason) {
        report(reason + "  /  The recording stays in " + juce::String(take.takes.front().file.parent_path().string()) +
               ". KJ offers it again at the next start");
    };
    if (take.takes.empty()) return;
    if (work.generation != state.generation) { keep("Another project opened before the recording was ready"); return; }
    const auto& project = *state.view.project;
    std::vector<Command> commands;
    std::vector<std::filesystem::path> files;
    std::vector<std::optional<std::size_t>> placed; // The track of each asset.
    for (std::size_t i = 0; i < take.takes.size(); ++i) {
        if (!work.contents[i]) continue;
        const auto track = std::ranges::find(project.tracks, TrackId{take.takes[i].source.track}, &Track::id);
        const bool known = !work.recovered && track != project.tracks.end();
        placed.push_back(known ? std::optional(static_cast<std::size_t>(track - project.tracks.begin())) : std::nullopt);
        files.push_back(take.takes[i].file);
        commands.emplace_back(AdmitAudioAsset{take_name(project, known ? track->name : "Recovered", known ? 0 : files.size() - 1), work.contents[i]});
    }
    if (commands.empty()) {
        if (work.failure.isNotEmpty()) keep("The recording could not be read: " + work.failure);
        else {
            report(take.failure.empty() ? juce::String("Nothing was recorded") : "Recording failed: " + juce::String(take.failure), !take.failure.empty());
            for (const auto& entry : take.takes) {
                std::error_code ignored;
                std::filesystem::remove(entry.file, ignored);
            }
        }
        return;
    }
    const TempoIndex timing(project.tempos, work.recovered ? 48'000 : take.rate); // A recovered take has no place in the song.
    auto place = work.recovered ? std::nullopt
                     : take.plan.mode == RecordingMode::free ? place_take(timing, take.origin, take.delay, take.frames)
                     : place_take(timing, take.plan.from, take.plan.to, take.began, take.delay, take.frames);
    const auto passes = work.recovered ? LoopTakes{} : loop_takes(take.delay, take.loop, take.frames, take.completed, max_audio_takes);
    // The first pass of a loop makes the item, and the others are takes of it in the same recording.
    if (!passes.offsets.empty()) place = TakePlacement{take.plan.from, passes.offsets.front(), take.loop};
    try {
        const auto base = state.view.revision;
        const auto most = std::numeric_limits<std::size_t>::max();
        const auto ids = state.preview(commands, base, most).created_assets;
        if (place) {
            // What lies under the take is split at its edges and muted, never removed.
            const Tick from = place->start, to = timing.tick({timing.frame(from).value + place->frames});
            std::vector<Command> edits;
            std::vector<std::size_t> rows;
            for (const auto row : placed) if (row) rows.push_back(*row);
            const bool ranged = take.plan.mode != RecordingMode::free;
            clear_range(state, rows, from, to, ranged ? edge_milliseconds : 0, edits);
            for (std::size_t i = 0; i < placed.size(); ++i)
                if (placed[i]) commands.emplace_back(AddAudioRegion{project.tracks[*placed[i]].id, ids[i], place->start, place->offset, place->frames});
            // Assets count their IDs apart from items, so these edits may come first and keep the IDs of the preview.
            commands.insert(commands.begin(), edits.begin(), edits.end());
            if (ranged) {
                const auto created = state.preview(commands, base, most).created;
                const auto fade = std::min<std::uint64_t>(place->frames / 2, std::uint64_t{take.rate} * edge_milliseconds / 1000);
                auto item = created.size() - rows.size();
                for (std::size_t i = 0; i < placed.size(); ++i) {
                    if (!placed[i]) continue;
                    const AudioRegionId region{created[item++]};
                    commands.emplace_back(SetRegionFades{region, fade, fade});
                    for (std::size_t pass = 1; pass < passes.offsets.size(); ++pass)
                        commands.emplace_back(AddTake{region, ids[i], passes.offsets[pass], false});
                    if (passes.chosen) commands.emplace_back(SelectTake{region, passes.chosen});
                }
            }
        }
        const auto result = state.commit_result(commands, base);
        for (std::size_t i = 0; i < files.size(); ++i) kept_takes.push_back({files[i], state.generation, result.created_assets.at(i)});
    } catch (const std::exception& error) {
        keep("The recording could not be added: " + error_text(error));
        return;
    }
    if (work.recovered) {
        report("Added " + juce::String(static_cast<int>(files.size())) + " recovered recording(s) to the audio assets", false);
        return;
    }
    juce::StringArray problems;
    if (!take.failure.empty()) problems.add("the disk refused more audio: " + juce::String(take.failure));
    if (work.failure.isNotEmpty()) problems.add("one file could not be read: " + work.failure);
    if (take.lost) problems.add(seconds(take.lost, take.rate) + " were lost because the disk was too slow");
    if (take.dropouts) problems.add("the audio device dropped sound " + juce::String(take.dropouts) + " time(s). A larger buffer helps");
    if (take.reached_limit) problems.add("the take reached the longest possible length");
    if (!place) problems.add(take.plan.mode == RecordingMode::punch ? "it ended before the punch, so it is only in the audio assets"
                                                                    : "it is shorter than the round trip, so it is only in the audio assets");
    if (passes.passes > passes.offsets.size())
        problems.add("an item holds " + juce::String(static_cast<int>(max_audio_takes)) + " takes, so the first " +
                     juce::String(static_cast<int>(passes.passes - passes.offsets.size())) + " passes are only in the audio asset");
    if (std::ranges::any_of(placed, [](const auto& row) { return !row; })) problems.add("a track is gone, so its take is only in the audio assets");
    const auto summary = "Recorded " + (passes.offsets.size() > 1 ? juce::String(static_cast<int>(passes.offsets.size())) + " takes (T for the next one)"
                                                                 : seconds(place && take.plan.mode != RecordingMode::free ? place->frames : take.frames, take.rate)) + ", moved back by " +
                         juce::String(1000.0 * static_cast<double>(take.delay) / take.rate, 1) + " ms";
    // The next try, or Play, starts where this one did.
    if (take.plan.mode != RecordingMode::free && !transport.running() && !transport.recording()) {
        transport.update(state.view.project);
        transport.seek(take.origin);
    }
    report(problems.isEmpty() ? summary : summary + "  /  " + problems.joinIntoString("  /  "), !problems.isEmpty());
}

void Workspace::settle_takes() {
    if (transport.recording()) transport.end_take_now();
    if (auto take = transport.finished_take()) pending_takes.push_back({std::move(*take), state.generation});
    while (!pending_takes.empty()) {
        if (!take_job.joinable()) start_take_job();
        take_job.join();
        auto take = std::move(pending_takes.front());
        pending_takes.pop_front();
        commit_take(take);
    }
}

// After a crash or a power cut the files of the last takes are complete up to the last second.
void Workspace::offer_recovered_takes() {
    if (recovered_offered || !recordings || recordings->recovered().empty()) return;
    if (!isShowing() || state.opening || chooser || recovery_scan.valid() || recovery_found || recovery_panel ||
        juce::Component::getCurrentlyModalComponent()) return;
    recovered_offered = true;
    const auto count = recordings->recovered().size();
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    juce::AlertWindow::showAsync(juce::MessageBoxOptions()
        .withIconType(juce::MessageBoxIconType::QuestionIcon)
        .withTitle("Recordings from an earlier session")
        .withMessage("KJ ended before " + juce::String(static_cast<int>(count)) + " recording(s) were saved in a project. " +
                     (count > most_recovered ? "The " + juce::String(static_cast<int>(most_recovered)) + " oldest can be added now." : juce::String()))
        .withButton("Add to Project").withButton("Not Now").withButton("Delete").withAssociatedComponent(this),
        [guard](int button) {
            if (!guard || !guard->recordings) return;
            const auto& found = guard->recordings->recovered();
            if (button == 1) guard->add_recovered_takes();
            else if (button == 3) {
                for (const auto& file : found) {
                    std::error_code ignored;
                    std::filesystem::remove(file, ignored);
                }
            }
        });
}

void Workspace::add_recovered_takes() {
    const auto& found = recordings->recovered();
    PendingTake work{{}, state.generation, true, {}, {}};
    work.take.frames = 1; // Files without audio are not among the recovered ones.
    for (std::size_t i = 0; i < std::min(found.size(), most_recovered); ++i) work.take.takes.push_back({{}, found[i]});
    pending_takes.push_back(std::move(work));
}

// A measured delay belongs to one device, rate and buffer.
void Workspace::load_input_timing() {
    if (timed_device == transport.output_generation()) return;
    timed_device = transport.output_generation();
    transport.measured_round_trip.reset();
    transport.recording_offset = 0;
    transport.probe_message.clear();
    const auto key = transport.device_key();
    if (!preferences || key.isEmpty()) return;
    const auto stored = preferences->getXmlValue("inputTiming");
    const auto* entry = stored ? stored->getChildByAttribute("device", key) : nullptr;
    if (!entry) return;
    if (const auto value = entry->getIntAttribute("measured", -1); value >= 0) transport.measured_round_trip = value;
    transport.recording_offset = std::clamp(entry->getIntAttribute("offset"), -max_recording_offset, max_recording_offset);
}

void Workspace::store_input_timing() {
    const auto key = transport.device_key();
    if (!preferences || key.isEmpty()) return;
    auto stored = preferences->getXmlValue("inputTiming");
    if (!stored || !stored->hasTagName("INPUTS")) stored = std::make_unique<juce::XmlElement>("INPUTS");
    if (auto* old = stored->getChildByAttribute("device", key)) stored->removeChildElement(old, true);
    if (transport.measured_round_trip || transport.recording_offset) {
        auto* entry = stored->createNewChildElement("INPUT");
        entry->setAttribute("device", key);
        if (transport.measured_round_trip) entry->setAttribute("measured", static_cast<int>(*transport.measured_round_trip));
        entry->setAttribute("offset", static_cast<int>(transport.recording_offset));
    }
    preferences->setValue("inputTiming", stored.get());
}

} // namespace kj::ui
