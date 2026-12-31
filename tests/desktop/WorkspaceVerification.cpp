#include "workspace/AudioImport.hpp"
#include "workspace/Workspace.hpp"
#include "workspace/AudioSettings.hpp"
#include "workspace/FolderSettings.hpp"

#include <utility>
#include <iostream>
#include <future>
#include <set>
#include <sstream>
#include <kj/api.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/analysis.hpp>
#include <kj/asset_media.hpp>
#include <kj/media_services.hpp>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace kj::ui {
namespace {
juce::MouseEvent mouse(juce::Component& target, juce::Point<int> point, int clicks = 1,
                      juce::Point<int> down = {}, bool dragged = false, int modifiers = 0) {
    auto source = juce::Desktop::getInstance().getMainMouseSource();
    return {source, point.toFloat(), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier | modifiers),
            1.0f, 0, 0, 0, 0, &target, &target, juce::Time::getCurrentTime(),
            dragged ? down.toFloat() : point.toFloat(), juce::Time::getCurrentTime(), clicks, dragged};
}

bool image(juce::Component& workspace, const juce::File& destination, float scale) {
    if (destination.existsAsFile() && !destination.deleteFile()) return false;
    auto stream = destination.createOutputStream();
    if (!stream) return false;
    const auto bitmap = workspace.createComponentSnapshot(workspace.getLocalBounds(), true, scale);
    return bitmap.isValid() && juce::PNGImageFormat().writeImageToStream(bitmap, *stream);
}

std::string text_of(const Project& project) {
    std::ostringstream out;
    write_project(out, project);
    return out.str();
}

juce::File fixture_file(const char* name) {
    return juce::File(juce::String::fromUTF8(KJ_TEST_FIXTURES)).getChildFile(name);
}

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Type>
Type* control(juce::Component& parent, const juce::String& name) {
    for (auto* child : parent.getChildren()) {
        if (auto* candidate = dynamic_cast<Type*>(child)) {
            if (candidate->getTitle() == name) return candidate;
            if constexpr (std::is_base_of_v<juce::Button, Type>)
                if (candidate->getButtonText() == name) return candidate;
        }
        if (auto* found = control<Type>(*child, name)) return found;
    }
    return nullptr;
}

template<class Type>
Type* first_child(juce::Component& parent) {
    for (auto* child : parent.getChildren()) {
        if (auto* found = dynamic_cast<Type*>(child); found && found->isVisible()) return found;
        if (auto* found = first_child<Type>(*child)) return found;
    }
    return nullptr;
}
} // namespace

bool Workspace::verify_channel_rack(const juce::File& folder) {
    using namespace std::chrono_literals;
    const auto evidence = folder.getNonexistentChildFile("channel-rack", "");
    try {
        require(evidence.createDirectory().wasOk(), "Cannot create Channel Rack evidence directory");
        setSize(1280, 800);
        require(keyPressed(juce::KeyPress('r', juce::ModifierKeys::ctrlModifier, 'r')) && rack.isVisible(),
                "The Channel Rack shortcut did not open the panel");
        rack.create.onClick();
        const auto pattern_id = state.selection.pattern;
        require(pattern_id.value != 0 && state.dirty(), "The rack New button did not create a dirty pattern");
        const auto fixture = fixture_file("yard-signal/yard-signal.kj");
        const auto sample_project = load_project(fixture.getFullPathName().toWideCharPointer());
        const auto& original_sample = sample_project.assets.front();
        state.commit({AdmitAudioAsset{original_sample.name, original_sample.content}});
        const auto tracks = state.commit({AddTrack{"Sampler"}, AddTrack{"Melody"}});
        const TrackId sampler{tracks[0]}, melody{tracks[1]};
        const auto& sample_device = sample_project.tracks.front().instrument;
        const auto& voice_device = sample_project.tracks.back().instrument;
        state.commit({AssignInstrument{sampler, sample_device.type}, AssignInstrument{melody, voice_device.type},
            BindDeviceAudio{sampler, sample_device.audio_bindings.front().id, {1}},
            AddPatternLane{pattern_id, sampler, "Pulse"}, AddPatternLane{pattern_id, melody, "Melody"}});
        const auto source = find_pattern(*state.view.project, pattern_id)->lanes.front().source;
        const auto notes = [&] { return find_source(*state.view.project, source)->notes; };
        const juce::Point<int> first{rack.step_x(0) + 10, rack.row_y(0) + 12};
        const auto fourth = first.withX(rack.step_x(3) + 10);
        const auto base = state.view.revision;
        const auto initial_notes = state.view.project;
        rack.mouseDown(mouse(rack, first));
        rack.mouseDrag(mouse(rack, fourth, 1, first, true));
        require(notes().empty(), "Paint gesture published before release");
        rack.mouseUp(mouse(rack, fourth));
        require(notes().size() == 4 && state.view.revision == base + 1, "Paint was not a single canonical edit");
        std::stringstream api_batch;
        api_batch << "KJ-EDIT 1\n";
        for (const auto start : {0, 240, 480, 720})
            api_batch << "sources.add-note " << source.value << ' ' << start << " 240 60 100\n";
        Session api_session(*initial_notes, state.devices);
        const auto api_paint = api_session.commit(0, read_batch(api_batch));
        require(*api_paint.state.project == *state.view.project, "API and rack paint produced different musical snapshots");
        rack.mouseDown(mouse(rack, first));
        rack.mouseDrag(mouse(rack, fourth, 1, first, true));
        rack.mouseUp(mouse(rack, fourth));
        require(notes().empty(), "Erase did not remove the painted notes");
        dispatch(undo);
        require(notes().size() == 4, "Undo did not restore the erase gesture");
        rack.mouseDown(mouse(rack, first));
        rack.mouseDrag(mouse(rack, fourth, 1, first, true));
        rack.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        rack.mouseUp(mouse(rack, fourth));
        require(notes().size() == 4, "Cancel published a partial gesture");
        rack.mouseDown(mouse(rack, first));
        state.commit({RenamePattern{pattern_id, "Blank project production"}});
        rack.mouseUp(mouse(rack, first));
        require(notes().size() == 4, "Stale rack gesture changed canonical notes");
        rack.select_step(0, false);
        rack.select_step(2, true);
        rack.velocity.setValue(72);
        rack.apply_velocity.onClick();
        require(notes().front().data.velocity == 72 && notes()[2].data.velocity == 72 && notes().back().data.velocity != 72,
                "Velocity edit did not apply to the selected steps");
        rack.roll.onClick();
        require(state.selection.editing(*state.view.project).source->id == source &&
                state.selection.editing(*state.view.project).track->id == sampler, "Piano Roll resolved the wrong source or instrument");
        const auto note = notes().front();
        auto changed = note.data;
        changed.start.value += 9;
        const auto old_snap = roll.snap;
        roll.snap = 9;
        state.selection.notes = {note.id};
        require(nudge(juce::KeyPress(juce::KeyPress::rightKey)), "Piano Roll did not move the rack note");
        roll.snap = old_snap;
        require(rack.cell_at(rack.project(*rack.selected_lane()), 0, *rack.selected_lane()).complex,
                "Rack failed to mark off-grid edits");
        rack.mouseDown(mouse(rack, first));
        rack.mouseUp(mouse(rack, first));
        require(notes().front().id == note.id && notes().front().data == changed, "An ambiguous step deleted a note");
        const auto before_resolution = state.view.revision;
        rack.resolution.setSelectedId(5, juce::dontSendNotification);
        rack.resolution.onChange();
        require(state.view.revision == before_resolution && notes().front().data == changed, "Grid resolution changed notes");
        rack.keyPressed(juce::KeyPress(juce::KeyPress::downKey));
        rack.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey));
        const auto& lane = *rack.selected_lane();
        require(lane.track == melody && find_source(*state.view.project, lane.source)->notes.size() == 1,
                "Keyboard step edit used the wrong lane");

        rack.place.onClick();
        const auto origin = juce::Point<int>{header_width + 3, ruler_height + 12};
        const auto shift = origin.translated(static_cast<int>(arrangement.timeline.x(960) - arrangement.timeline.x(0)), 0);
        arrangement.mouseDown(mouse(arrangement, origin));
        arrangement.mouseDrag(mouse(arrangement, shift, 1, origin, true));
        arrangement.mouseUp(mouse(arrangement, shift));
        require(state.view.project->pattern_placements.front().start == Tick{960}, "Arrangement drag did not move the pattern");
        dispatch(undo);
        require(state.view.project->pattern_placements.front().start == Tick{}, "Undo did not restore the pattern position");
        for (int i = 1; i < 8; ++i) dispatch(duplicate_linked);
        dispatch(make_unique);
        const auto composition = state.view.project;
        require(composition->pattern_placements.size() == 8 && composition->patterns.size() == 2 &&
            composition->pattern_placements.front().pattern != composition->pattern_placements.back().pattern,
            "Arrangement did not produce seven linked occurrences and an independent fill");
        const auto destination = evidence.getChildFile("blank-workflow.kj");
        state.save(destination.getFullPathName().toWideCharPointer());
        require(load(destination) && *state.view.project == *composition && !state.dirty(), "Save/reopen changed the pattern graph");
        auto render = render_signal(*state.view.project, {48'000, {}, true}, state.devices);
        require(render.audio.channels() == 2 && render.scheduled_note_frames > 0, "Stereo arrangement render was empty");
        save_wave(evidence.getChildFile("blank-workflow.wav").getFullPathName().toWideCharPointer(), render.audio);
        require(load(fixture, true), "Cannot reopen the production fixture");
        show_channel_rack();
        const auto before_loop = state.view;
        const auto pre_dirty = state.dirty();
        juce::String profile = "BLOCKED: No usable audio endpoint for the pattern callback.";
        if (transport.open()) {
            const auto preparation_started = std::chrono::steady_clock::now();
            const auto arrangement_plan = prepare_playback(*before_loop.project, 48'000, state.devices);
            require(std::ranges::any_of(arrangement_plan.voices, [](const auto& voice) { return voice.tail_end > voice.end; }),
                    "Pattern schedule omitted one-shot or release tails");
            const auto preparation_us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - preparation_started).count();
            std::vector<std::pair<std::uint64_t, int>> boundaries;
            for (const auto& voice : arrangement_plan.voices) {
                boundaries.emplace_back(voice.begin, 1);
                boundaries.emplace_back(voice.tail_end, -1);
            }
            std::ranges::sort(boundaries);
            int active_voices = 0, peak_voices = 0;
            for (const auto& boundary : boundaries) {
                active_voices += boundary.second;
                peak_voices = std::max(peak_voices, active_voices);
            }
            std::size_t decoded_bytes = 0;
            for (const auto& asset : before_loop.project->assets)
                if (asset.content) decoded_bytes += asset.content->samples().size_bytes();
            const auto started = std::chrono::steady_clock::now();
            const auto loop = transport.loop_pattern(state.selection.pattern, state.view.project);
            require(loop == TransportError::none, "Pattern loop did not start");
            const auto preparing_us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started).count();
            const auto concurrent = [project = state.view.project, this] {
                return render_signal(*project, {48'000, {}, true}, state.devices);
            };
            auto offline = std::async(std::launch::async, concurrent);
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            bool wrapped = false;
            Tick previous{};
            while (!wrapped && std::chrono::steady_clock::now() < deadline) {
                timerCallback();
                const auto now = transport.position();
                wrapped = now < previous && previous.value > 1920;
                previous = now;
                juce::Thread::sleep(5);
            }
            require(wrapped && transport.running() && transport.observed_signal(), "Pattern callback did not loop with signal");
            require(offline.get().scheduled_note_frames > 0, "Concurrent arrangement render was empty");
            require(state.view.project == before_loop.project && state.view.revision == before_loop.revision &&
                    state.dirty() == pre_dirty, "Preview changed project state");
            const auto* active_pattern = find_pattern(*before_loop.project, state.selection.pattern);
            const auto sample_note = find_source(*before_loop.project, active_pattern->lanes.front().source)->notes.front();
            const auto edit_start = std::chrono::steady_clock::now();
            for (unsigned i = 0; i < 10; ++i) {
                auto data = sample_note.data;
                data.velocity = 74 + i;
                state.commit({EditNote{sample_note.id, data}});
                require(transport.running(), "Step edit stopped the running pattern");
            }
            const auto edit_us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - edit_start).count();
            for (unsigned i = 0; i < 10; ++i) state.history(false);
            require(*state.view.project == *before_loop.project && state.dirty() == pre_dirty,
                    "Undo did not restore the edits made during the loop");
            profile = "PASS: mixed sampler and synth loop with concurrent offline render and ten live MIDI edits. "
                "Arrangement preparation: " + juce::String(preparation_us) + " us, "
                + juce::String(arrangement_plan.voices.size()) + " prepared occurrences, "
                + juce::String(peak_voices) + " concurrent voices, " + juce::String(decoded_bytes) + " decoded bytes. "
                "Loop handoff: " + juce::String(preparing_us) + " us. Ten edit handoffs: " + juce::String(edit_us) +
                " us. " + transport.profile();
            transport.stop();
            dispatch(play);
            require(transport.running() && transport.pattern_context().value == 0,
                    "Arrangement playback did not resume after leaving loop mode");
            dispatch(stop);
        }
        timerCallback();
        rack.resolution.setSelectedId(3, juce::dontSendNotification);
        rack.resolution.onChange();
        {
            // The readout beside Loop Pattern, with or without an audio device (ADR-087).
            const auto before = state.view;
            const auto song = pattern_loop_tempo(*before.project, state.selection.pattern, transport.position());
            require(!rack.tempo.isEnabled() && rack.tempo.getValue() * 1000 == song.milli_bpm, "The rack does not show the tempo of the next loop");
            rack.loop.onClick();
            timerCallback();
            require(transport.loop_tempo() == song && rack.tempo.isEnabled(), "The loop does not use the tempo that was shown");
            rack.tempo.setValue(97, juce::sendNotificationSync);
            timerCallback();
            require(transport.loop_tempo()->milli_bpm == 97'000 && transport.loop_tempo()->source == LoopTempoSource::chosen &&
                    effective_tempo.getText() == "97 BPM", "The readout did not set the tempo of the loop");
            require(image(*this, evidence.getChildFile("rack-loop-tempo.png"), 2), "Loop tempo capture failed");
            effective_tempo.showEditor();
            effective_tempo.getCurrentTextEditor()->setText("88.5");
            effective_tempo.hideEditor(false);
            require(transport.loop_tempo()->milli_bpm == 88'500, "The transport tempo did not set the tempo of the loop");
            rack.tempo.chosen(0);
            require(transport.loop_tempo() == song, "The loop does not follow the song again");
            transport.stop();
            timerCallback();
            require(!rack.tempo.isEnabled() && state.view.project == before.project && state.view.revision == before.revision,
                    "Choosing a tempo for listening changed the project");
        }
        rack.open_roll();
        dark = false;
        change_theme();
        require(image(*this, evidence.getChildFile("rack-light-1280x800.png"), 1), "Light rack capture failed");
        dark = true;
        change_theme();
        setSize(850, 600);
        show_piano = false;
        resized();
        require(image(*this, evidence.getChildFile("rack-dark-850x600-150pct.png"), 1.5f), "Compact rack capture failed");
        evidence.getChildFile("workflow.txt").replaceWithText("PASS: Channel Rack gestures, history, shared source, "
            "step velocity, placement repetition, variation, save/reopen and stereo export.\n" + profile);
        return true;
    } catch (const std::exception& e) {
        evidence.getChildFile("workflow.txt").replaceWithText("FAIL: " + juce::String(e.what()));
        std::cerr << "Channel Rack: " << e.what() << '\n';
        return false;
    }
}

bool Workspace::capture(const juce::File& folder) {
    try {
        require(folder.createDirectory().wasOk(), "Cannot create screenshot directory");
        setSize(1280, 800);
        const auto layers = folder.getChildFile("layers.kj");
        if (layers.existsAsFile()) {
            require(load(layers, true), "Cannot load audio arrangement");
            dark = true;
            change_theme();
            require(image(*this, folder.getChildFile("tracks.png"), 1), "Audio view failed");
            show_channel_rack();
            require(image(*this, folder.getChildFile("floating.png"), 1), "Rack popup failed");
            return true;
        }
        require(image(*this, folder.getChildFile("empty-dark-1280x800.png"), 1), "Empty dark screenshot failed");
        dark = false;
        change_theme();
        require(image(*this, folder.getChildFile("empty-light-1280x800.png"), 1), "Empty screenshot failed");
        const auto capture_matrix = [&](const juce::String& prefix) {
            for (const bool night : {false, true}) {
                dark = night;
                change_theme();
                for (const auto width : {1280, 1920}) {
                    setSize(width, width == 1280 ? 800 : 1080);
                    for (const auto scale : {100, 150, 200}) {
                        const auto file = prefix + (night ? "-dark-" : "-light-") + juce::String(width) +
                                          "-" + juce::String(scale) + ".png";
                        require(image(*this, folder.getChildFile(file), static_cast<float>(scale) / 100.0f),
                                "Mixer matrix capture failed");
                    }
                }
            }
        };
        const auto sessions = folder.getSiblingFile("sessions");
        if (sessions.getChildFile("Concrete36.kj").existsAsFile()) {
            capture_matrix("empty");
            require(load(sessions.getChildFile("Concrete36.kj"), true), "Cannot load dense project");
            const auto& channel = state.view.project->tracks.front();
            state.selection.choose(channel.id, {}, false);
            state.publish();
            capture_matrix("production");
            dispatch(mixer_view);
            capture_matrix("mix");
            dispatch(mixer_view);
            state.selection.choose(channel.id, channel.clips.front().id, false);
            state.selection.piano = true;
            state.publish();
            capture_matrix("notes");
            require(load(sessions.getChildFile("Arc.kj"), true), "Cannot load Arc");
            dispatch(pattern_library);
            show_channel_rack();
            capture_matrix("arc");
            return true;
        }
        dispatch(mixer_view);
        capture_matrix("empty-mixer");
        dispatch(mixer_view);
        dark = false;
        change_theme();
        setSize(1280, 800);
        require(load(fixture_file("evening-desktop.kj"), true), "Cannot load representative session");
        const auto& track = state.view.project->tracks.front();
        state.selection.choose(track.id, track.clips.front().id, false);
        state.selection.piano = true;
        state.selection.notes = {source_of(*state.view.project, track.clips.front()).notes.front().id, source_of(*state.view.project, track.clips.front()).notes[1].id};
        state.publish();
        require(image(*this, folder.getChildFile("workspace-light-1280x800.png"), 1), "Light screenshot failed");
        state.selection.notes = {source_of(*state.view.project, track.clips.front()).notes.front().id};
        state.publish();
        show_properties({280, getHeight() / 2});
        require(image(*this, folder.getChildFile("note-inspector-150pct.png"), 1.5f), "Inspector screenshot failed");
        close_properties();
        const auto y = roll.getHeight() - 5 - static_cast<int>(source_of(*state.view.project, track.clips.front()).notes.front().data.velocity) *
                       (velocity_height - 12) / 127;
        const juce::Point<int> down{keyboard_width + 1, y + 1};
        roll.mouseDown(mouse(roll, down));
        roll.mouseDrag(mouse(roll, down.translated(0, -15), 1, down, true));
        require(image(*this, folder.getChildFile("velocity-gesture.png"), 1), "Velocity screenshot failed");
        roll.cancel();
        dark = true;
        change_theme();
        setSize(1920, 1080);
        require(image(*this, folder.getChildFile("workspace-dark-1920x1080.png"), 1), "Dark screenshot failed");
        setSize(960, 640);
        require(image(*this, folder.getChildFile("compact-dark-200pct.png"), 2), "Compact screenshot failed");
        if (!state.devices.effects().empty() && state.view.project->tracks.size() >= 2) {
            const auto first = state.view.project->tracks[0].id;
            const auto second = state.view.project->tracks[1].id;
            const GroupId group{state.view.project->next_id};
            const auto* fx = state.devices.effects().front();
            const auto type = std::string(fx->id);
            state.commit({AddGroup{"Parallel"}, SetOutput{second, group}, SetSend{first, group, -900},
                          AddInsert{first.value, type, fx->initial}, AddInsert{group.value, type, fx->initial}});
            state.selection.choose(first, {}, false);
            state.publish();
            if (!show_mixer) dispatch(mixer_view);
            capture_matrix("routing");
            // ADR-076: every send has its knob in the mixer and in the signal path.
            const GroupId echo{state.commit({AddGroup{"Echo"}}).front()};
            const SendId cue{state.commit({AddSend{first, echo, -300, true}}).front()};
            state.commit({SetSendEnabled{state.view.project->tracks[0].sends[0].id, false}});
            auto* knob = control<juce::Slider>(mixer, "Send level to Echo");
            require(knob, "The mixer hides the second send");
            knob->setValue(-12, juce::sendNotificationSync);
            require(find_send(state.view.project->tracks[0], echo)->gain == -1200 && find_send(state.view.project->tracks[0], echo)->id == cue,
                    "The send knob did not reach its send");
            capture_matrix("sends");
            for (int i = 3; i <= 8; ++i) {
                const GroupId more{state.commit({AddGroup{"Bus " + std::to_string(i)}}).front()};
                state.commit({AddSend{first, more, -100 * i, i % 2 == 0}});
            }
            setSize(1280, 800);
            require(image(*this, folder.getChildFile("sends-eight.png"), 2), "Eight sends capture failed");
            setSize(960, 640);
            require(image(*this, folder.getChildFile("sends-compact.png"), 2), "Compact sends capture failed");
            state.commit({RenameTrack{first, "Long track name / separate room microphones / wide stereo pair"}});
            setSize(1280, 800);
            require(image(*this, folder.getChildFile("routing-overflow.png"), 1), "Overflow capture failed");
        }
        folder.getChildFile("capture.txt").replaceWithText("PASS: JUCE Workspace components rendered offscreen.");
        return true;
    } catch (const std::exception& e) {
        folder.getChildFile("capture.txt").replaceWithText("FAIL: " + juce::String(e.what()));
        return false;
    }
}

// ADR-062: the analysis panel hears a melody of two phrases, proposes cuts that the musician can edit, and changes the
// Sampler only through its public operations, in one undo step each. Then an audio item with a change of key is analyzed
// and moved to a key without any instrument.
void Workspace::verify_sample_analysis(const juce::File& folder, std::function<void(bool)> done, int phase, int waits) {
    try {
        constexpr unsigned rate = 44'100;
        // The melody twice, the second time a semitone higher.
        const auto sing = [](int repeats) {
            constexpr std::array melody{60, 64, 67, 69, 67, 65, 64, 62, 60, 67, 64, 60};
            std::vector<float> samples(static_cast<std::size_t>(repeats) * rate * 13 / 2);
            for (int repeat = 0; repeat < repeats; ++repeat) {
                for (std::size_t i = 0; i < melody.size(); ++i) {
                    const auto first = static_cast<std::size_t>((6.5 * repeat + 0.5 * static_cast<double>(i) + (i > 6 ? 0.5 : 0)) * rate);
                    const auto hz = 440 * std::exp2((melody[i] + repeat - 69) / 12.0);
                    for (std::size_t f = 0; f < rate / 2; ++f) {
                        const auto t = static_cast<double>(f) / rate, phase_at = juce::MathConstants<double>::twoPi * hz * t;
                        const auto level = 0.4 * std::min({1.0, t / 0.005, (0.5 - t) / 0.02}) * std::exp(-2 * t);
                        samples[first + f] = static_cast<float>(level * (std::sin(phase_at) + std::sin(2 * phase_at) / 2 + std::sin(3 * phase_at) / 3));
                    }
                }
            }
            return samples;
        };
        const auto again = [&](int next, int count) {
            require(count < 1000, "The sample analysis did not finish");
            juce::Timer::callAfterDelay(20, [this, folder, done, next, count] { verify_sample_analysis(folder, done, next, count); });
        };
        if (phase == 0) {
            require(folder.createDirectory().wasOk(), "Cannot create the verification folder");
            setSize(1280, 800);
            const Command asset[]{AdmitAudioAsset{"Two phrases", AssetMedia::create(rate, 1, sing(1))}};
            state.commit(asset, state.view.revision);
            const auto id = state.view.project->assets.front().id;
            const TrackId track{state.commit({AddTrack{"Melody"}}).front()};
            state.commit({AssignInstrument{track, "kj.sampler"}, BindDeviceAudio{track, "sample", id}});
            state.selection.track = track;
            show_instrument(track);
            auto* listen = control<LampButton>(instrument_editor, "Analyze sample");
            require(listen && listen->isEnabled(), "Missing sample analysis");
            listen->onClick();
            again(1, 0);
            return;
        }
        if (phase == 3) {
            auto* panel = arrangement.item_panel.getComponent();
            require(panel != nullptr, "The item panel closed");
            if (panel->listening()) {
                again(3, waits + 1);
                return;
            }
            const auto item = [&] { return state.view.project->tracks.back().regions.front(); };
            require(panel->heard() && panel->heard()->keys.sections.size() == 2, "The item analysis missed the change of key");
            const auto& sections = panel->heard()->keys.sections;
            require(sections[0].key.tonic == 0 && sections[1].key.tonic == 1 && sections[0].key.scale == SampleScale::major &&
                    std::abs(static_cast<double>(sections[1].frames.start) / rate - 6.5) < 0.6, "The item keys are wrong");
            require(panel->readout.getText().startsWith("Key changes: C major, then C# major"), "The item readout is wrong");
            require(image(*panel, folder.getChildFile("item-analysis.png"), 2), "Could not capture the item analysis");
            panel->target.setSelectedId(6, juce::sendNotificationSync);
            panel->match.onClick();
            const auto pitch = item().pitch;
            require(std::abs(pitch - 500) < 10 || std::abs(pitch - 400) < 10, "Match Key did not move the item");
            require(panel->heard().has_value(), "Changing the pitch forgot the analysis");
            panel->match.onClick();
            require(item().pitch == pitch, "Matching a key twice moved the item again");
            dispatch(undo);
            require(item().pitch == 0, "Undo did not restore the item pitch");
            // ADR-063: the proposed tempo is a draft until it is confirmed. Halves, taps and marks correct it.
            auto& tempo = panel->tempo;
            const auto confirmed = [&] { return find_asset(*state.view.project, item().asset)->tempo; };
            const auto reads = [&](double bpm) { return tempo.tempo() && std::abs(tempo.tempo()->milli_bpm / 1000.0 - bpm) < 0.6; };
            const auto quiet = state.view.revision;
            require(reads(120) && !tempo.confirmed() && !confirmed(), "The likely tempo was not proposed as a draft");
            tempo.half.onClick();
            require(reads(60), "Half tempo failed");
            tempo.twice.onClick();
            require(reads(120), "Double tempo failed");
            for (int i = 0; i < 8; ++i) tempo.tapped(1000 + 600 * i + (i == 5 ? 20 : 0));
            require(reads(100), "Tapping did not find the tempo");
            tempo.clear.onClick();
            require(!tempo.tempo(), "Clear kept the draft");
            tempo.beats.setText("26", false);
            tempo.beats.onReturnKey();
            require(reads(120) && tempo.marks()->beats == 26, "Counted beats did not give the tempo");
            tempo.move_last(static_cast<double>(rate) * 26);
            require(reads(60), "Dragging the second mark did not change the tempo");
            tempo.bpm.setText("120", false);
            tempo.bpm.onReturnKey();
            tempo.move_first(rate / 2.0);
            require(state.view.revision == quiet, "Editing a draft changed the project");
            tempo.confirm.onClick();
            require(tempo.confirmed() && confirmed() == AssetTempo{120'000, rate / 2, 4}, "Confirm did not keep the tempo");
            require(state.view.revision == quiet + 1, "Confirming took more than one step");
            dispatch(undo);
            require(!confirmed() && !tempo.confirmed(), "Undo did not remove the confirmed tempo");
            arrangement.item_panel.deleteAndZero();
            // The melody is in C major. Chords of D major a tone above clash with it.
            const TrackId keys{state.commit({AddTrack{"Keys"}}).front()};
            state.commit({AssignInstrument{keys, "kj.poly-synth"}, AddClip{keys, "Chords", {}, {13 * 960}}});
            const auto clip = state.view.project->tracks.back().clips.front().id;
            constexpr std::array chords{std::array{50, 62, 66, 69}, std::array{55, 62, 67, 71}, std::array{57, 61, 64, 69}, std::array{50, 62, 66, 69}};
            std::vector<Command> notes;
            for (std::size_t bar = 0; bar < chords.size(); ++bar)
                for (const auto pitch : chords[bar])
                    notes.push_back(AddNote{clip, {{static_cast<std::int64_t>(bar) * 3840}, {bar == 3 ? 900 : 3800}, static_cast<unsigned>(pitch), 90}});
            state.commit(notes, state.view.revision);
            const auto& sung = state.view.project->assets.front();
            const TrackId lead{state.commit({AddTrack{"Lead"}}).front()};
            const AudioRegionId fitted{state.commit({AddAudioRegion{lead, sung.id, {}, 0, sung.metadata.frames}}).front()};
            arrangement.item_panel = new ItemProperties(state, theme, fitted, arrangement.item_sound);
            arrangement.addAndMakeVisible(arrangement.item_panel.getComponent());
            arrangement.item_panel->advice.use_base({keys});
            arrangement.item_panel->advice.ask.onClick();
            again(4, 0);
            return;
        }
        if (phase == 4) {
            auto* panel = arrangement.item_panel.getComponent();
            require(panel != nullptr, "The item panel closed");
            auto& advice = panel->advice;
            if (advice.busy()) {
                again(4, waits + 1);
                return;
            }
            const auto item = [&] { return state.view.project->tracks.back().regions.front(); };
            require(advice.answer() && advice.answer()->notes.answer != FitAnswer::fits && !advice.clashes().empty(), "The clashes were missed");
            const auto better = advice.answer()->notes.proposals;
            require(!better.empty() && better.front() == 2, "The better transposition was missed");
            advice.go_to(0);
            require(transport.position().value > 1800 && transport.position().value < 1930, "Clicking a clash did not go to it");
            require(image(*panel, folder.getChildFile("item-fit.png"), 2), "Could not capture the advice");
            const auto before = advice.clashes().size();
            const auto quiet = state.view.revision;
            advice.lamps[static_cast<std::size_t>(2 + fit_reach)].onClick();
            require(advice.chosen() == 2 && advice.clashes().size() <= before && state.view.revision == quiet, "Choosing a transposition failed");
            advice.apply.onClick();
            require(std::abs(item().pitch - 200) < 10 && state.view.revision == quiet + 1 && advice.answer(), "Apply did not change the item in one step");
            require(!advice.apply.isEnabled() && advice.headline().startsWith("Applied"), "An applied choice was questioned");
            dispatch(undo);
            require(item().pitch == 0 && advice.apply.isEnabled(), "Undo did not take the advice back");
            state.commit({SetTrackMute{state.view.project->tracks[state.view.project->tracks.size() - 2].id, true}});
            require(!advice.answer(), "Advice about another base stayed");
            // At exit JUCE deletes an open box after the workspace, so a closed panel must not call back.
            panel->close();
            bool called = false;
            const auto playing = std::exchange(arrangement.item_sound.playing, [&called] { return called = true, false; });
            arrangement.item_panel.deleteAndZero();
            arrangement.item_sound.playing = playing;
            require(!called, "A closed item panel still used the workspace");
            require(folder.getChildFile("sample-analysis.txt").replaceWithText(
                "PASS: analysis, proposed cuts edited and applied, applied cut moved, key matched, undo, item key change and pitch, "
                "tempo halved, tapped, marked and confirmed, advice shown, applied and undone.\n"),
                "Cannot record results");
            done(true);
            return;
        }
        auto* listen = control<LampButton>(instrument_editor, "Analyze sample");
        require(listen != nullptr, "The analysis panel disappeared");
        if (listen->getName() == "CANCEL") {
            again(phase, waits + 1);
            return;
        }
        require(listen->getToggleState(), "The sample analysis failed");
        const auto track = instrument_editor.shown();
        const auto value = [&](const char* id) {
            const auto& tracks = state.view.project->tracks;
            const auto effective = state.devices.effective(std::ranges::find(tracks, track, &Track::id)->instrument);
            return *device_value(effective, id);
        };
        auto* markers = control<SourceMarkers>(instrument_editor, "Sample markers");
        auto* apply = control<juce::TextButton>(instrument_editor, "Apply cuts");
        auto* clear = control<juce::TextButton>(instrument_editor, "Remove all cuts");
        auto* phrases = control<LampButton>(instrument_editor, "Cut at phrases");
        auto* notes = control<LampButton>(instrument_editor, "Cut at notes");
        require(markers && apply && clear && phrases && notes && !apply->isEnabled(), "Missing cut controls");
        const auto place = [&](double fraction) {
            return juce::Point<int>(2 + juce::roundToInt(fraction * (markers->getWidth() - 4)), markers->getHeight() / 2);
        };
        if (phase == 1) {
            const auto committed = state.view.revision;
            phrases->onClick();
            require(markers->shown_divisions().size() == 1 && std::abs(markers->shown_divisions()[0] - 4 / 6.5) < 0.005,
                    "The phrase cut is not at the second phrase");
            notes->onClick();
            require(markers->shown_divisions().size() == 11 && phrases->getToggleState() == false, "The note cuts are wrong");
            // Move the first cut, add one in the pause and take the last one away.
            const auto from = place(markers->shown_divisions()[0]), to = from.translated(20, 0);
            markers->mouseDown(mouse(*markers, from));
            markers->mouseDrag(mouse(*markers, to, 1, from, true));
            markers->mouseUp(mouse(*markers, to, 1, from, true));
            markers->mouseDown(mouse(*markers, place(3.7 / 6.5), 1, {}, false, juce::ModifierKeys::altModifier));
            const auto last = place(markers->shown_divisions().back());
            markers->mouseDown(mouse(*markers, last, 2));
            markers->mouseDoubleClick(mouse(*markers, last, 2));
            markers->mouseUp(mouse(*markers, last, 2));
            const auto wanted = markers->shown_divisions();
            require(wanted.size() == 11 && state.view.revision == committed, "Editing proposed cuts changed the project");
            require(image(*this, folder.getChildFile("sample-analysis-proposed.png"), 2), "Could not capture the proposed cuts");
            apply->onClick();
            require(value("slices") == ParameterValue{std::int32_t{12}} && markers->shown_divisions().size() == wanted.size(),
                    "Apply did not cut the sample");
            for (std::size_t i = 0; i < wanted.size(); ++i)
                require(std::abs(markers->shown_divisions()[i] - wanted[i]) < 1e-6, "A cut moved when it was applied");
            // An applied cut moves with the same gesture, as one edit.
            const auto applied = state.view.revision;
            markers->mouseDown(mouse(*markers, to));
            markers->mouseDrag(mouse(*markers, from, 1, to, true));
            markers->mouseUp(mouse(*markers, from, 1, to, true));
            require(state.view.revision > applied && std::abs(markers->shown_divisions()[0] - 0.5 / 6.5) < 0.005,
                    "Dragging an applied cut did not move the slice");
            auto* match = control<juce::TextButton>(instrument_editor, "Match Key");
            auto* key = control<juce::ComboBox>(instrument_editor, "Target Key");
            require(match && key && match->isEnabled(), "Missing key controls");
            key->setSelectedId(3, juce::sendNotificationSync);
            match->onClick();
            again(2, 0);
            return;
        }
        require(value("tune") == ParameterValue{std::int32_t{2}}, "Match Key did not move C major to D major");
        require(image(*this, folder.getChildFile("sample-analysis.png"), 2), "Could not capture the sample analysis");
        dispatch(undo);
        dispatch(undo);
        dispatch(undo);
        instrument_editor.refresh();
        require(value("slices") == ParameterValue{std::int32_t{1}} && value("tune") == ParameterValue{std::int32_t{0}} &&
                markers->shown_divisions().empty(), "Three undo steps did not restore the sample");
        close_instrument();
        const Command asset[]{AdmitAudioAsset{"A cappella", AssetMedia::create(rate, 1, sing(2))}};
        state.commit(asset, state.view.revision);
        const TrackId vocal{state.commit({AddTrack{"Vocal"}}).front()};
        const auto& added = state.view.project->assets.back();
        const AudioRegionId region{state.commit({AddAudioRegion{vocal, added.id, {}, 0, added.metadata.frames}}).front()};
        arrangement.item_properties(region, {400, 300});
        require(arrangement.item_panel && arrangement.item_panel->analyze.isEnabled(), "Missing item analysis");
        // The call-out closes whenever the application is not in front, so the rest of the check hosts the panel itself.
        if (auto* box = arrangement.item_panel->findParentComponentOfClass<juce::CallOutBox>()) box->dismiss();
        arrangement.item_panel = new ItemProperties(state, theme, region, arrangement.item_sound);
        arrangement.addAndMakeVisible(arrangement.item_panel.getComponent());
        arrangement.item_panel->analyze.onClick();
        again(3, 0);
    } catch (const std::exception& error) {
        folder.getChildFile("sample-analysis.txt").replaceWithText("FAIL: " + juce::String(error.what()));
        std::cerr << error.what() << '\n';
        done(false);
    }
}

void Workspace::verify_assets_ui(const juce::File& folder, std::function<void(bool)> done, int step) {
    try {
        const auto source = folder.getChildFile("local-source.wav");
        const auto inputs = folder.getParentDirectory().getChildFile("codec-fixtures");
        const bool codecs = inputs.isDirectory();
        const auto saved = folder.getChildFile("asset-workspace.kj");
        const auto copied = folder.getChildFile("asset-copy.kj");
        if (step == 0) {
            require(folder.createDirectory().wasOk(), "Cannot create the verification folder");
            const auto objects = fixture_file("after-hours/after-hours.kj.kj-assets").findChildFiles(juce::File::findFiles, false);
            require(objects.size() == 4 && objects[0].copyFileTo(source), "Cannot stage original WAV input");
            setSize(1280, 800);
            dispatch(assets_view);
            require(!isInterestedInFileDrag({"demo.txt"}), "Unsupported file drag accepted");
            require(isInterestedInFileDrag({"demo.MP3", "demo.flac", "demo.ogg", "demo.aiff", "demo.WAV"}),
                    "Audio drop filter is inconsistent");
            juce::StringArray paths;
            if (codecs) {
                for (const auto* name : {"long.wav", "float.wav", "tone.flac", "tone.ogg", "tone.mp3", "tone.aiff"})
                    paths.add(inputs.getChildFile(name).getFullPathName());
            } else paths.add(source.getFullPathName());
            filesDropped(paths, arrangement.getX() + header_width, arrangement.getY() + 50);
        }
        if (asset_busy) {
            require(step < 500, "Desktop import did not complete");
            juce::Timer::callAfterDelay(20, [this, folder, done = std::move(done), step] {
                verify_assets_ui(folder, done, step + 1);
            });
            return;
        }
        if (!codecs) {
            // #218: a click at frame 4,000 of 9,600, encoded with LAME. Only the decoder of the desktop can show where it lands.
            const auto mp3 = file_path(fixture_file("click.mp3"));
            const auto peak = [](const ImportedAudio& audio) {
                const auto& samples = audio.content->samples();
                return std::ranges::max_element(samples, {}, [](float value) { return std::abs(value); }) - samples.begin();
            };
            const auto exact = audio_import::read(mp3), whole = audio_import::read(mp3, audio_import::convert_whole);
            require(exact.delay && exact.delay->known && exact.delay->removed_start == 1105 &&
                    exact.content->metadata().frames == 9600 && std::abs(peak(exact) - 4000) <= 1, "An MP3 click moved");
            require(whole.delay && !whole.delay->known && std::abs(peak(whole) - 5105) <= 1, "The whole MP3 lost its delay");
        }
        if (codecs) {
            require(state.view.project->tracks.size() == 6 && state.view.project->assets.size() == 6,
                    "Mixed format drop failed");
            dispatch(undo);
            require(state.view.project->tracks.empty() && state.view.project->assets.empty(), "Partial batch undo");
            dispatch(redo);
            state.save(saved.getFullPathName().toWideCharPointer());
            require(load(saved, true), "Cannot reopen converted audio");
            for (const auto& asset : state.view.project->assets) {
                require(asset.content && asset.metadata.channels == 2 && asset.metadata.rate == 48000 &&
                        asset.metadata.frames >= 47000 && asset.content->waveform()[64].high > 0.01f,
                        "Decoded audio is missing, silent or misaligned");
            }
            const auto& media = state.view.project->assets.front().metadata;
            require(media.bytes > 16 * 1024 * 1024 && media.frames == 180 * 48000, "Long file was truncated");
            require(image(*this, folder.getChildFile("audio.png"), 1), "Audio capture failed");
            done(true);
            return;
        }
        require(state.view.project->assets.size() == 1, "The selected WAV was not admitted");
        require(state.view.project->tracks.size() == 1 && !state.view.project->tracks.front().regions.empty(),
                "WAV drop did not create an audio region");
        require(image(*this, folder.getChildFile("dropped-wave.png"), 1), "Drop capture failed");
        dispatch(undo);
        require(state.view.project->tracks.empty() && state.view.project->assets.empty(), "Drop undo split the transaction");
        dispatch(redo);
        state.commit({RemoveTrack{state.view.project->tracks.front().id}});
        const auto id = state.view.project->assets.front().id;
        const auto* asset = find_asset(*state.view.project, id);
        require(asset && asset->content && !asset->content->waveform().empty(), "Missing decoded asset waveform");
        auto* library = control<juce::ListBox>(assets, "Project audio assets");
        auto* filter = control<juce::TextEditor>(assets, "Search audio assets");
        require(library && filter, "Missing asset search and list controls");
        filter->setText("no match", false);
        filter->onTextChange();
        require(library->getListBoxModel()->getNumRows() == 0, "Library filter did not apply");
        filter->setText("local", false);
        filter->onTextChange();
        require(library->getListBoxModel()->getNumRows() == 1, "Library did not find the imported asset");
        filter->clear();
        filter->onTextChange();
        assets.select(id);
        auto* rename = control<juce::TextEditor>(assets, "Asset name. Press Enter to rename.");
        require(rename != nullptr, "Missing asset name editor");
        rename->setText("Imported Pulse", false);
        rename->onReturnKey();
        require(state.view.project->assets.front().name == "Imported Pulse", "Asset rename did not reach Session");
        auto* audition = control<juce::TextButton>(assets, "Audition");
        require(audition && audition->isEnabled(), "Missing asset audition");
        audition->onClick();
        require(!transport.running(), "Audition started the arrangement");
        dispatch(add_track);
        const auto track = state.selection.track;
        show_instrument(track);
        auto* type = control<juce::ComboBox>(instrument_editor, "Instrument type");
        require(type != nullptr, "Missing instrument type selector");
        int sampler_id = 0;
        for (int i = 0; i < type->getNumItems(); ++i)
            if (type->getItemText(i) == "Sampler") sampler_id = type->getItemId(i);
        require(sampler_id != 0, "Sampler absent from the instrument catalog");
        type->setSelectedId(sampler_id, juce::sendNotificationSync);
        auto* binding = control<juce::ComboBox>(instrument_editor, "Sample");
        require(binding && binding->getNumItems() == 2, "Audio binding selector has no imported audio");
        binding->setSelectedId(2, juce::sendNotificationSync);
        require(bound_audio_asset(state.view.project->tracks.front().instrument, "sample") == id,
            "The resource selector did not commit the binding");
        auto* markers = control<kj::ui::SourceMarkers>(instrument_editor, "Sample markers");
        require(markers != nullptr, "Missing sample markers over the waveform");
        require(markers->has_markers(), "The sample markers are empty");
        require(markers->getWidth() > 100 && markers->getHeight() > 50, "The sample markers have no room");
        {
            // Drag the start marker from the left edge to the middle of the waveform.
            const auto from = juce::Point<int>(2, markers->getHeight() / 2);
            const auto to = juce::Point<int>(markers->getWidth() / 2, markers->getHeight() / 2);
            markers->mouseDown(mouse(*markers, from));
            markers->mouseDrag(mouse(*markers, to, 1, from, true));
            markers->mouseUp(mouse(*markers, to, 1, from, true));
            const auto start = state.devices.effective(state.view.project->tracks.front().instrument);
            const auto moved = std::get<double>(*device_value(start, "start"));
            require(moved > 40 && moved < 60, "Dragging the start marker did not trim the sample");
        }
        state.commit({SetDeviceParameter{track, "mode", std::int32_t{2}, "kj.sampler"},
                      SetDeviceParameter{track, "loop-start", 62.0, "kj.sampler"},
                      SetDeviceParameter{track, "loop-end", 88.0, "kj.sampler"}});
        instrument_editor.refresh();
        require(image(*this, folder.getChildFile("asset-instrument.png"), 1), "Could not capture the instrument editor");
        close_instrument();
        const auto clip = state.commit({AddClip{track, "Pulse", {}, {bar}}}).front();
        state.selection.choose(track, {clip}, false);
        state.selection.piano = true;
        state.publish();
        const juce::Point<int> note{keyboard_width + 16, ruler_height + 48};
        roll.mouseDown(mouse(roll, note));
        roll.mouseUp(mouse(roll, note));
        require(!state.view.project->sources.front().notes.empty(), "Piano roll did not insert a note");
        const auto score = state.view.project;
        const auto render = render_production_signal(*score, {}, state.devices);
        require(analyze_signal(render.audio).peak > 0.02, "Imported sample was absent from the production render");
        dispatch(mixer_view);
        assets.select(id);
        dark = false;
        change_theme();
        require(image(*this, folder.getChildFile("asset-library.png"), 1), "Could not capture the asset library");
        dispatch(dark_theme);
        require(image(*this, folder.getChildFile("asset-library-dark.png"), 1.5f), "Could not capture dark assets at 150%");
        dispatch(dark_theme);
        save_project_to(std::filesystem::path(saved.getFullPathName().toWideCharPointer()));
        require(saved.existsAsFile() && source.deleteFile(), "Could not remove the disposable original WAV");
        require(load(saved, true), "Cannot reopen the managed project");
        require(render_production_signal(*state.view.project, {}, state.devices).audio.stereo == render.audio.stereo,
            "Reopen changed the rendered samples");
        save_project_to(std::filesystem::path(copied.getFullPathName().toWideCharPointer()));
        require(copied.existsAsFile() && load(copied, true), "Cannot reopen Save As");
        export_to(folder.getChildFile("asset-export.wav"));
        if (export_job.joinable()) export_job.join();
        require(folder.getChildFile("asset-export.wav").getSize() > 44, "Sample export failed");
        const bool audio = transport.open();
        juce::String profile;
        if (audio) {
            dispatch(play);
            juce::Thread::sleep(400);
            dispatch(stop);
            require(transport.observed_signal(), "The device callback did not observe sample playback");
            profile = "Single track. " + transport.profile();
            transport.manager.closeAudioDevice();
            const auto demo = fixture_file("after-hours/after-hours.kj");
            require(load(demo, true), "Cannot load the five-track callback fixture");
            const auto demo_score = state.view.project;
            Transport mixed(state.devices, true);
            require(mixed.control({TransportAction::play}, demo_score) == TransportError::none,
                "The callback could not start the sample production fixture");
            const auto start = std::chrono::steady_clock::now();
            const auto full = render_production_signal(*demo_score, {}, state.devices);
            const auto export_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();
            require(analyze_signal(full.audio).peak > 0.1, "The five-track render had no musical signal");
            juce::Thread::sleep(900);
            mixed.stop();
            require(mixed.observed_signal(), "No device signal while mixing five tracks");
            profile += "\nPASS: four sample tracks and Poly Synth with concurrent offline rendering ("
                + juce::String(export_ms) + " ms). " + mixed.profile();
        }
        require(folder.getChildFile("asset-desktop.txt").replaceWithText(
            "PASS: local WAV import, waveform, search, rename, resource control, piano-roll note, stereo render, Save As and export.\n"
            + (audio ? "PASS: device callback observed playback. " + profile :
                       juce::String("BLOCKED: no audio output for the hardware callback."))), "Cannot record results");
        // ADR-096: a file dropped on the audio of an effect, here in the generic editor, is imported and bound in one undo step.
        const auto owner = state.view.project->tracks.front().id.value;
        state.commit({AddInsert{owner, "kj.convolver", 0}});
        const auto slot = state.view.project->tracks.front().inserts.back().id;
        show_fx_editor(owner, slot);
        require(fx_controls != nullptr, "The IR Loader did not open");
        auto* zone = dynamic_cast<juce::FileDragAndDropTarget*>(control<juce::Component>(*fx_controls, "IR B audio"));
        const juce::StringArray dropped{fixture_file("click.mp3").getFullPathName()};
        require(zone != nullptr, "The IR Loader has no slot for a file");
        require(zone->isInterestedInFileDrag(dropped), "A slot refuses an MP3");
        require(!zone->isInterestedInFileDrag({"demo.txt"}), "A slot takes a text file");
        const auto before = state.view;
        zone->filesDropped(dropped, 5, 5);
        const auto wait = std::make_shared<std::function<void(int)>>();
        *wait = [this, folder, done, before, owner, slot, wait](int turn) {
            if (asset_busy && turn < 500) {
                juce::Timer::callAfterDelay(20, [wait, turn] { (*wait)(turn + 1); });
                return;
            }
            const auto* insert = find_insert(owner, slot);
            const auto bound = insert ? bound_audio_asset(insert->state, "ir-b") : AudioAssetId{};
            const bool loaded = state.view.revision == before.revision + 1 && bound.value && bound == state.view.project->assets.back().id;
            dispatch(undo);
            const auto* restored = find_insert(owner, slot);
            const bool ok = loaded && restored && !bound_audio_asset(restored->state, "ir-b").value &&
                            state.view.project->assets.size() == before.project->assets.size();
            if (!ok) std::cerr << (loaded ? "Undo did not take a dropped file back\n" : "A dropped file was not imported and bound in one step\n");
            close_fx_editor();
            if (ok) verify_instrument_drops(folder, done);
            else done(false);
        };
        (*wait)(0);
    } catch (const std::exception& error) {
        folder.getChildFile("asset-desktop.txt").replaceWithText("FAIL: " + juce::String(error.what()));
        std::cerr << error.what() << '\n';
        done(false);
    }
}

// #249: a file that is dropped on a track with a sample instrument, or on its panel, loads there in one undo step.
void Workspace::verify_instrument_drops(const juce::File& folder, std::function<void(bool)> done) {
    struct Drop { std::string type; bool panel; };
    const auto left = std::make_shared<std::vector<Drop>>(std::vector<Drop>{{"kj.sampler", true}, {"kj.drum", false}, {"kj.sampler", false}});
    // An AIFF that is named .wav, as collections hold them.
    const auto file = folder.getChildFile("Amen.wav");
    const auto next = std::make_shared<std::function<void()>>();
    *next = [this, folder, done, left, file, next] {
        try {
            if (left->empty()) {
                close_instrument();
                // Where no instrument takes it, the file becomes a new audio track, and the preview says so.
                const auto place = drop_place({file.getFullPathName()}, arrangement.getPosition() + juce::Point<int>(header_width + 200, arrangement.getHeight() - 5));
                require(place.possible && !place.target && place.words.startsWith("New audio track") && !place.line.isEmpty(), "The empty arrangement takes no file");
                return done(true);
            }
            const auto [type, panel] = left->back();
            left->pop_back();
            close_instrument();
            const TrackId track{state.commit({AddTrack{"Drop"}}).front()};
            state.commit({AssignInstrument{track, type}});
            state.selection.choose(track, {}, false);
            state.publish();
            if (panel) show_instrument(track);
            const juce::StringArray files{file.getFullPathName()};
            const auto at = panel ? instrument_panel.getPosition() + juce::Point<int>(80, 12)
                                  : arrangement.getPosition() + arrangement.track_area(track).getCentre();
            fileDragMove(files, at.x, at.y);
            require(drop_hint.isVisible(), "A drag shows no preview");
            require(image(*this, folder.getChildFile(juce::String(type) + (panel ? "-panel" : "-track") + "-drop.png"), 1), "Cannot capture the preview");
            const auto before = state.view;
            filesDropped(files, at.x, at.y);
            require(!drop_hint.isVisible(), "The preview outlived the drop");
            const auto wait = std::make_shared<std::function<void(int)>>();
            *wait = [this, done, next, wait, before, track](int turn) {
                if (asset_busy && turn < 500) return juce::Timer::callAfterDelay(20, [wait, turn] { (*wait)(turn + 1); });
                try {
                    const auto& tracks = state.view.project->tracks;
                    const auto found = std::ranges::find(tracks, track, &Track::id);
                    const auto& binding = state.devices.resolve(found->instrument)->audio_bindings.front();
                    require(state.view.revision == before.revision + 1 && tracks.size() == before.project->tracks.size() && found->regions.empty() &&
                                bound_audio_asset(found->instrument, binding.id).value, "A drop did not load the file into the instrument in one step");
                    if (!binding.level.empty())
                        require(std::get<double>(*device_value(state.devices.effective(found->instrument), binding.level)) > 0, "The dropped sample is silent");
                    dispatch(undo);
                    require(state.view.project->assets.size() == before.project->assets.size(), "Undo kept a part of the drop");
                    (*next)();
                } catch (const std::exception& error) {
                    std::cerr << error.what() << '\n';
                    done(false);
                }
            };
            (*wait)(0);
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            done(false);
        }
    };
    juce::AudioBuffer<float> tone(1, 4'800);
    for (int i = 0; i < tone.getNumSamples(); ++i) tone.setSample(0, i, 0.5f * std::sin(static_cast<float>(i) * 0.05f));
    setVisible(true); // Off the screen, but found under the mouse.
    if (show_mixer) dispatch(mixer_view); // It would hide the arrangement.
    static_cast<void>(file.deleteFile());
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    auto writer = juce::AiffAudioFormat().createWriterFor(stream, juce::AudioFormatWriterOptions{}.withSampleRate(48'000).withNumChannels(1).withBitsPerSample(16));
    if (!writer || !writer->writeFromAudioSampleBuffer(tone, 0, tone.getNumSamples())) return done(false);
    writer.reset(); // Completes the file.
    (*next)();
}

bool Workspace::verify_production(const juce::File& folder) {
    const auto run = folder.getChildFile("run-" + juce::Uuid().toString());
    try {
        require(run.createDirectory().wasOk(), "Cannot create production verification directory");
        setSize(1280, 800);
        const auto fixture = fixture_file("copper-coast.kj");
        require(load(fixture, true), "Cannot load Copper Coast");
        const auto before = state.view.project;
        const auto track = before->tracks.front().id;
        require(keyPressed(juce::KeyPress('m', juce::ModifierKeys::ctrlModifier, 0)) && mixer.isVisible(),
                "Mixer shortcut did not open the panel");
        auto* select = control<juce::TextButton>(mixer, "Bass");
        require(select && select->onClick, "No Bass selection control");
        select->onClick();
        require(state.selection.track == track, "Strip selection did not reach the workspace");
        dispatch(instrument_view);
        auto* type = control<juce::ComboBox>(instrument_editor, "Instrument type");
        require(type && instrument_panel.isVisible() && control<juce::ComboBox>(instrument_editor, "Oscillator waveform") &&
                control<juce::Slider>(instrument_editor, "Release"), "The instrument editor controls are missing");
        require(image(*this, folder.getChildFile("instrument-editor.png"), 1), "Could not capture the instrument editor");
        {
            // #240: the X closes the panel without an edit, and the panel opens again.
            const auto revision = state.view.revision;
            auto* close = control<CloseButton>(instrument_panel, "Close panel");
            require(close && close->isVisible() && close->getWantsKeyboardFocus() &&
                    instrument_panel.getLocalBounds().contains(close->getBounds()), "The instrument panel has no X");
            close->onClick();
            require(!instrument_panel.isVisible() && state.view.revision == revision, "The X did not close the instrument panel");
            dispatch(instrument_view);
            // #249: its title moves it, it stays inside the workspace and it opens again where it was left.
            require(instrument_panel.getParentComponent() == this && !instrument_panel.isOnDesktop(), "The instrument is not a panel inside the workspace");
            const auto place = instrument_panel.getPosition();
            const juce::Point<int> title{60, 10};
            const auto drag = [&](juce::Point<int> by) {
                instrument_panel.mouseDown(mouse(instrument_panel, title));
                instrument_panel.mouseDrag(mouse(instrument_panel, title + by, 1, title, true));
            };
            drag({-40, 25});
            const auto moved = instrument_panel.getPosition();
            require(moved != place && panel_room().contains(instrument_panel.getBounds()), "The title did not move the instrument panel");
            drag({-5000, -5000});
            require(panel_room().contains(instrument_panel.getBounds()), "The instrument panel left the workspace");
            instrument_panel.setTopLeftPosition(moved);
            require(instrument_panel.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)) && !instrument_panel.isVisible(),
                    "Escape did not close the instrument panel");
            dispatch(instrument_view);
            require(instrument_panel.getPosition() == moved, "The instrument panel forgot its place");
            type = control<juce::ComboBox>(instrument_editor, "Instrument type");
        }
        type->setSelectedId(1, juce::sendNotificationSync);
        require(state.view.project->tracks.front().instrument.type == "kj.reference-sine",
                "Instrument selection did not reach the project");
        require(!control<juce::ComboBox>(instrument_editor, "Oscillator waveform"),
                "The previous provider's editor controls survived replacement");
        type->setSelectedId(2, juce::sendNotificationSync);
        auto* wave = control<juce::ComboBox>(instrument_editor, "Oscillator waveform");
        auto* release = control<juce::Slider>(instrument_editor, "Release");
        require(wave && release, "The editor did not rebuild the reselected provider's controls");
        wave->setSelectedId(4, juce::sendNotificationSync);
        release->setValue(295, juce::sendNotificationSync);
        const auto& instrument = state.view.project->tracks.front().instrument;
        require(device_value(instrument, "waveform") && *device_value(instrument, "waveform") == ParameterValue{std::int32_t{3}} &&
                device_value(instrument, "release") && *device_value(instrument, "release") == ParameterValue{std::int32_t{295}},
                "Waveform or envelope edit did not commit");
        dark = false;
        change_theme();
        require(image(*this, run.getChildFile("instrument-light.png"), 1), "Instrument capture failed");
        close_instrument();
        auto* gain = control<juce::Slider>(mixer, "Track gain");
        auto* pan = control<juce::Slider>(mixer, "Track pan");
        auto* master = control<juce::Slider>(mixer, "Master gain");
        auto* mute = control<juce::TextButton>(mixer, "Mute");
        auto* solo = control<juce::TextButton>(mixer, "Solo");
        require(gain && pan && master && mute && solo, "Mixer controls are missing");
        {
            // UX-006: a short mixer turns each volume fader into a knob beside the pan knob, then back.
            const auto full = mixer.getBounds();
            mixer.setBounds(full.withHeight(250));
            require(gain->getSliderStyle() == juce::Slider::RotaryHorizontalVerticalDrag &&
                    master->getSliderStyle() == juce::Slider::RotaryHorizontalVerticalDrag,
                    "A short mixer kept its faders");
            require(gain->getHeight() >= 40 && gain->getX() > pan->getX() && gain->getY() == pan->getY(),
                    "The volume knob is not beside the pan knob");
            require(image(mixer, run.getChildFile("mixer-compact.png"), 1), "Compact mixer capture failed");
            mixer.setBounds(full);
            require(gain->getSliderStyle() == juce::Slider::LinearVertical, "A tall mixer did not restore its faders");
        }
        {
            // MIX-010: the lamp is one edit, and leaves the mix as it was when it goes out.
            auto* polarity = control<LampButton>(mixer, "Invert polarity");
            require(polarity && polarity->isVisible() && !polarity->getToggleState(), "The polarity lamp is missing");
            const auto start = state.view.revision;
            for (const bool on : {true, false}) {
                polarity->setToggleState(on, juce::dontSendNotification);
                polarity->onClick();
                require(state.view.project->tracks.front().mix.inverted == on && polarity->getToggleState() == on,
                        "The polarity lamp did not change the track");
                if (on) require(image(mixer, run.getChildFile("mixer-polarity.png"), 1), "Polarity capture failed");
            }
            require(state.view.revision == start + 2, "The polarity lamp did not make one transaction per click");
        }
        const auto base = state.view.revision;
        gain->onDragStart();
        gain->setValue(-10, juce::sendNotificationSync);
        gain->setValue(-8, juce::sendNotificationSync);
        gain->setValue(-6, juce::sendNotificationSync);
        require(state.view.revision == base, "Fader drag published intermediate edits");
        require(gain->getParentComponent()->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)), "Escape did not cancel the fader drag");
        gain->onDragEnd();
        require(state.view.revision == base && std::abs(gain->getValue() + 1.8) < 0.001, "A cancelled fader drag changed the project");
        gain->onDragStart();
        gain->setValue(-6, juce::sendNotificationSync);
        gain->onDragEnd();
        require(state.view.revision == base + 1 && state.view.project->tracks.front().mix.gain == -600,
                "Fader drag did not produce one transaction");
        dispatch(undo);
        require(state.view.project->tracks.front().mix.gain == before->tracks.front().mix.gain &&
                std::abs(gain->getValue() + 1.8) < 0.001, "Undo did not update the fader");
        dispatch(redo);
        require(gain->keyPressed(juce::KeyPress(juce::KeyPress::upKey)) &&
                state.view.project->tracks.front().mix.gain == -599, "Fader keyboard step did not commit");
        dispatch(undo);
        pan->setValue(-100, juce::sendNotificationSync);
        master->setValue(-3, juce::sendNotificationSync);
        mute->setToggleState(true, juce::dontSendNotification);
        mute->onClick();
        const auto listened = state.view.revision;
        solo->setToggleState(true, juce::dontSendNotification);
        solo->onClick();
        require(state.view.revision == listened, "Solo made a project revision");
        const auto mix = state.view.project->tracks.front().mix;
        require(mix == TrackMix{-600, -1000, true, true} && state.view.project->master_gain == -300 && state.dirty(),
                "Mixer controls did not publish the expected state");
        // ADR-073: undo reaches the mute, and what the musician listens to stays.
        dispatch(undo);
        require(state.view.project->tracks.front().mix == TrackMix{-600, -1000, false, true} && solo->getToggleState(),
                "Undo moved the Solo switch instead of the mute");
        solo->setToggleState(false, juce::dontSendNotification);
        solo->onClick();
        require(!any_solo(*state.view.project), "Solo did not end");
        const auto expected = state.view.project;
        Session parity(*before, state.devices);
        std::istringstream edit("KJ-EDIT 1\ntracks.set-instrument " + std::to_string(track.value) + " 0\n" +
            "tracks.set-instrument " + std::to_string(track.value) + " 1\n" +
            "instruments.set-parameter " + std::to_string(track.value) + " 0 3\n" +
            "instruments.set-parameter " + std::to_string(track.value) + " 5 295\n" +
            "tracks.set-gain " + std::to_string(track.value) + " -600\n" +
            "tracks.set-pan " + std::to_string(track.value) + " -1000\nmaster.set-gain -300\n");
        require(*parity.commit(0, read_batch(edit)).state.project == *expected, "GUI and API production settings disagree");
        state.selection.choose(track, expected->tracks.front().clips.front().id, false);
        state.publish();
        juce::String hardware = "NOT RUN: no usable isolated device";
        const auto playback = transport.control({TransportAction::play}, state.view.project);
        if (playback == TransportError::none) {
            for (int i = 0; i < 80 && transport.meter(track).peak.left == 0; ++i) juce::Thread::sleep(5);
            const auto peak = transport.meter(track).peak;
            require(peak.left > 0 && peak.right == 0, "Hard-left track meter did not observe the routed signal");
            const auto playing = state.view;
            const auto playing_position = transport.position();
            const auto selection = state.selection.clip;
            production_button.onClick();
            require(!show_mixer && arrangement.isVisible() && roll.isVisible(), "Production context lost");
            mixing.onClick();
            require(mixer.isVisible() && !roll.isVisible() && state.view.project == playing.project &&
                    state.view.revision == playing.revision && state.selection.clip == selection &&
                    transport.running() && transport.position().value >= playing_position.value, "Workspace switch interrupted playback");
            hardware = "PASS: workspace switch during playback and hard-left device meter. " + transport.profile();
            timerCallback();
        }
        require(image(*this, run.getChildFile("mixer-light.png"), 1), "Mixer capture failed");
        transport.stop();
        timerCallback();
        dark = true;
        change_theme();
        setSize(850, 600);
        require(image(*this, run.getChildFile("mixer-dark-200pct.png"), 2), "Compact mixer capture failed");
        const auto saved = run.getChildFile("production-gui.kj");
        state.save(saved.getFullPathName().toWideCharPointer());
        require(load(saved) && *state.view.project == *expected, "Production settings changed after reopen");
        const auto wave_file = run.getChildFile("production.wav");
        export_to(wave_file);
        if (export_job.joinable()) export_job.join();
        juce::MemoryBlock wav;
        require(wave_file.loadFileAsData(wav) && wav.getSize() > 44 &&
                juce::ByteOrder::littleEndianShort(static_cast<const char*>(wav.getData()) + 22) == 2,
                "Desktop export did not create stereo WAV");
        state.selection.choose(track, {}, false);
        state.publish();
        auto* create = control<juce::TextButton>(mixer, "+ Group");
        auto* destination = control<juce::ComboBox>(mixer, "Output destination");
        auto* insert = control<juce::ComboBox>(mixer, "Add insert");
        auto* bypass = control<juce::TextButton>(mixer, "Bypass");
        require(create && destination && insert && bypass, "Missing routing controls");
        create->onClick();
        const auto group = state.view.project->groups.front().id;
        destination->setSelectedId(2, juce::sendNotificationSync);
        require(state.view.project->tracks.front().output == group, "Destination did not commit");
        insert->setSelectedId(1, juce::sendNotificationSync);
        insert->setSelectedId(1, juce::sendNotificationSync);
        const auto original = state.view.project;
        auto* parameter = control<juce::Slider>(mixer, juce::String(std::string(state.devices.effects().front()->control)));
        require(parameter && parameter->getParentComponent(), "No effect parameter");
        parameter->onDragStart();
        parameter->setValue(100, juce::sendNotificationSync);
        require(parameter->getParentComponent()->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)),
                "Escape did not cancel insert gesture");
        parameter->onDragEnd();
        require(state.view.project == original, "Cancelled gesture published an edit");
        require(original->tracks.front().inserts.size() == 2, "Missing insert chain");
        {
            // The first insert is dragged below the second.
            setSize(1280, 800);
            dispatch(mixer_view);
            auto& path = *bypass->getParentComponent();
            std::vector<InsertRow*> rows;
            for (auto* child : path.getChildren()) if (auto* row = dynamic_cast<InsertRow*>(child)) rows.push_back(row);
            require(rows.size() == max_chain, "The signal path has no insert rows");
            const juce::Point<int> down{30, 8};
            const auto below = down.translated(0, rows[1]->getBottom() - rows[0]->getY());
            rows[0]->mouseDown(mouse(*rows[0], down));
            rows[0]->mouseDrag(mouse(*rows[0], below, 1, down, true));
            require(path.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)), "Escape did not cancel the insert drag");
            rows[0]->mouseUp(mouse(*rows[0], below, 1, down, true));
            require(state.view.project == original, "A cancelled insert drag published an edit");
            rows[0]->mouseDown(mouse(*rows[0], down));
            rows[0]->mouseDrag(mouse(*rows[0], below, 1, down, true));
            rows[0]->mouseUp(mouse(*rows[0], below, 1, down, true));
            dispatch(mixer_view);
            setSize(850, 600);
        }
        bypass->onClick();
        const auto& moved = state.view.project->tracks.front().inserts.back();
        require(moved.bypass && moved.id == original->tracks.front().inserts.front().id, "Reorder lost identity");
        dispatch(undo);
        dispatch(undo);
        require(*state.view.project == *original, "Insert undo failed");
        const auto committed = state.view;
        try {
            state.commit({RemoveGroup{group}});
            throw std::runtime_error("Referenced group deletion accepted");
        } catch (const Error&) {}
        require(state.view.project == committed.project, "Routing failure changed the snapshot");
        if (playback == TransportError::none) {
            transport.update(state.view.project);
            const auto prior_epoch = transport.output_generation();
            transport.manager.closeAudioDevice();
            require(!transport.plan_ready(), "Stale plan survived device close");
            transport.manager.restartLastAudioDevice();
            transport.update(state.view.project);
            require(transport.plan_ready() && transport.output_generation() != prior_epoch, "Routed device restart failed");
        }
        for (int i = 0; i < 10; ++i) dispatch(add_track);
        auto* viewport = control<juce::Viewport>(mixer, "Mixer tracks");
        require(viewport && viewport->getHorizontalScrollBar().isVisible(), "Mixer channels cannot scroll horizontally");
        viewport->setViewPosition(300, 0);
        require(viewport->getViewPositionX() == 300, "Track mixer could not navigate to later channels");
        {
            // #242: every group has its strip, whoever adds it, and the outputs and sends lead there.
            const auto before = state.view.project;
            const auto selection = state.selection.track;
            const auto strips = [&] {
                std::vector<juce::Slider*> found;
                const auto collect = [&](auto& self, juce::Component& parent) -> void {
                    for (auto* child : parent.getChildren()) {
                        if (auto* slider = dynamic_cast<juce::Slider*>(child); slider && slider->getTitle() == "Group gain") found.push_back(slider);
                        self(self, *child);
                    }
                };
                collect(collect, mixer);
                std::ranges::sort(found, {}, [&](const auto* slider) { return mixer.getLocalPoint(slider, juce::Point<int>{}).x; });
                return found;
            };
            const auto levels = [&] {
                const auto found = strips();
                return std::ranges::equal(found, state.view.project->groups, [](const auto* slider, const Group& item) {
                    return std::abs(slider->getValue() - item.gain / 100.0) < 0.001;
                });
            };
            require(strips().size() == 1, "The only group has no strip of its own");
            const GroupId room{state.commit({AddGroup{"Room"}}).front()};
            const GroupId delay{state.commit({AddGroup{"Delay"}}).front()};
            state.commit({SetGroupGain{room, -300}, SetGroupGain{delay, -900}});
            const auto three = strips();
            require(three.size() == 3 && levels() && state.selection.track == selection, "Groups added elsewhere did not get their strips at once");
            auto* bank = control<juce::Viewport>(mixer, "Mixer groups");
            require(bank && bank->isVisible(), "The groups have no section in the mixer");
            for (auto* slider : three)
                require(bank->getLocalBounds().contains(bank->getLocalArea(slider, slider->getLocalBounds())), "Three groups do not fit in the mixer");
            require(image(mixer, run.getChildFile("mixer-groups.png"), 1), "Groups capture failed");
            three[1]->setValue(-6, juce::sendNotificationSync);
            require(state.view.project->groups[1].gain == -600 && levels(), "A group fader changed another group");
            dispatch(undo);
            require(levels(), "Undo did not reach the group strip");
            state.commit({RemoveGroup{room}});
            require(strips().size() == 2 && levels(), "A removed group kept its strip");
            dispatch(undo);
            require(strips().size() == 3 && levels(), "Undo did not bring the group strip back");
            for (int i = static_cast<int>(state.view.project->groups.size()); i < static_cast<int>(max_groups); ++i)
                state.commit({AddGroup{"Bus " + std::to_string(i)}});
            require(strips().size() == max_groups && strips()[2] == three[2], "The mixer does not show every group");
            const auto last = state.view.project->groups.back().id;
            const auto first_track = state.view.project->tracks.front().id;
            state.commit({SetOutput{first_track, last}, AddSend{first_track, delay, -300}});
            const auto in_view = [&](std::size_t index) {
                auto* strip = strips()[index]->getParentComponent();
                return bank->getLocalBounds().contains(bank->getLocalArea(strip, strip->getLocalBounds()).withHeight(1));
            };
            const auto full = mixer.getBounds();
            // The docked mixer at its smallest height hides the signal path.
            mixer.set_docked(true);
            mixer.setBounds(full.withHeight(220));
            bank->setViewPosition(0, 0);
            require(!in_view(max_groups - 1), "Sixteen groups left no room for the tracks");
            auto* output = control<juce::Button>(mixer, "Output: " + juce::String(state.view.project->groups.back().name));
            require(output && output->isEnabled(), "The strip does not name its output");
            output->onClick();
            require(in_view(max_groups - 1) && state.selection.track == selection, "The output did not lead to its group");
            for (std::size_t i = 0; i < max_groups; ++i) {
                bank->setViewPosition(static_cast<int>(i) * strips()[i]->getParentComponent()->getWidth(), 0);
                require(in_view(i), "The smallest docked mixer hides a group");
            }
            require(image(mixer, run.getChildFile("mixer-groups-docked.png"), 1), "Docked groups capture failed");
            mixer.setBounds(full);
            mixer.set_docked(false);
            // The signal path has a row for the same send, which does not lead anywhere.
            const auto find_row = [&](auto& self, juce::Component& parent) -> SendRow* {
                for (auto* child : parent.getChildren()) {
                    if (auto* found = dynamic_cast<SendRow*>(child); found && found->follow && found->level.getTitle() == "Send level to Delay") return found;
                    if (auto* found = self(self, *child)) return found;
                }
                return nullptr;
            };
            auto* row = find_row(find_row, mixer);
            require(row, "The strip does not show its send");
            const juce::Point<int> name{row->getWidth() / 2, row->getHeight() / 2};
            row->mouseUp(mouse(*row, name));
            require(in_view(2), "The send did not lead to its group");
            require(image(mixer, run.getChildFile("mixer-groups-sixteen.png"), 1), "Sixteen groups capture failed");
            for (int i = 0; i < 40 && state.view.project->groups.size() > before->groups.size(); ++i) dispatch(undo);
            require(state.view.project->groups == before->groups && state.view.project->tracks == before->tracks, "Undo did not restore the routing");
            require(strips().size() == 1 && levels(), "Undo left strips of groups that are gone");
        }
        const auto bus_file = run.getChildFile("bus.kj");
        const auto save_bus = [&] {
            state.save(bus_file.getFullPathName().toWideCharPointer());
            require(!state.dirty(), "Group save left unsaved changes");
        };
        save_bus();
        state.commit({SetGroupGain{group, -600}});
        require(state.dirty(), "Group gain missed unsaved changes");
        save_bus();
        dispatch(undo);
        require(state.dirty(), "Undo of saved group gain missed unsaved changes");
        production_button.onClick();
        mixing.onClick();
        dispatch(redo);
        require(!state.dirty(), "Redo did not restore saved group gain");
        const auto* fx = state.devices.effects().front();
        state.commit({AddInsert{group.value, std::string(fx->id), fx->initial}});
        require(state.dirty(), "Group insert missed unsaved changes");
        save_bus();
        dispatch(undo);
        require(state.dirty(), "Undo of saved group insert missed unsaved changes");
        dispatch(redo);
        require(!state.dirty(), "Redo did not restore saved group insert");
        const auto bus_snapshot = state.view.project;
        require(load(bus_file) && *state.view.project == *bus_snapshot, "Group save/reopen mismatch");
        auto closed = std::make_shared<bool>(false);
        request_close([closed] { *closed = true; });
        require(*closed, "Clean project did not close directly");
        *closed = false;
        state.commit({BypassInsert{group.value, bus_snapshot->groups.front().inserts.front().id, true}});
        request_close([closed] { *closed = true; });
        require(!*closed, "Group bypass silently allowed close");
        require(state.dirty(), "Group bypass missed unsaved changes");
        {
            // Layout presets, the docked mixer, the FX chain window and the waveform display on real audio.
            const auto source = run.getChildFile("layout-source.wav");
            {
                // Stereo PCM16 at 48 kHz: a decaying low hit on every beat over a slowly swelling pad.
                constexpr std::uint32_t frames = 48000 * 6;
                juce::MemoryOutputStream wav;
                const auto u32 = [&](std::uint32_t v) { wav.writeInt(static_cast<int>(v)); };
                const auto u16 = [&](std::uint16_t v) { wav.writeShort(static_cast<short>(v)); };
                wav.write("RIFF", 4); u32(36 + frames * 4); wav.write("WAVEfmt ", 8);
                u32(16); u16(1); u16(2); u32(48000); u32(48000 * 4); u16(4); u16(16);
                wav.write("data", 4); u32(frames * 4);
                for (std::uint32_t i = 0; i < frames; ++i) {
                    const auto t = i / 48000.0;
                    const auto hit = std::exp(-std::fmod(t, 0.5) * 9) * std::sin(juce::MathConstants<double>::twoPi * 110 * t);
                    const auto pad = 0.25 * std::sin(juce::MathConstants<double>::twoPi * 220 * t) * (0.5 + 0.5 * std::sin(t * 1.7));
                    u16(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround((0.8 * hit + 0.4 * pad) * 32000))));
                    u16(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround((0.5 * hit + pad) * 32000))));
                }
                require(source.replaceWithData(wav.getData(), wav.getDataSize()), "Could not write the layout source");
            }
            const auto content = AssetMedia::import(std::filesystem::path(source.getFullPathName().toWideCharPointer()));
            state.replace(Project{"Mix layout", 120'000, 1, {}});
            state.commit({AdmitAudioAsset{"Loop", content}, AddTrack{"Drums"}, AddTrack{"Pad"}, AddGroup{"Drum bus"}});
            const auto& tracks = state.view.project->tracks;
            const auto drums = tracks[0].id, pad = tracks[1].id;
            const auto fx = state.devices.effects().front();
            state.commit({SetTrackAudio{drums, {1}, {0}}, SetTrackAudio{pad, {1}, {1920}},
                          AddInsert{drums.value, std::string(fx->id), fx->initial}, SetOutput{drums, state.view.project->groups.front().id}});
            {
                // Item properties: F2 opens them for the selected item; heal splits rejoins a split region.
                const auto item = state.view.project->tracks[0].regions.front();
                state.selection.choose_region(drums, item.id, false);
                state.publish();
                require(keyPressed(juce::KeyPress(juce::KeyPress::F2Key, 0, 0)) && arrangement.item_panel,
                        "F2 did not open the item properties");
                for (auto* toggle : {&arrangement.item_panel->mute, &arrangement.item_panel->reverse}) {
                    toggle->setToggleState(true, juce::dontSendNotification);
                    toggle->onClick();
                }
                arrangement.item_panel->gain().setValue(-6.0, juce::sendNotificationSync);
                const auto edited = state.view.project->tracks[0].regions.front();
                require(edited.muted && edited.reversed && edited.gain == -600, "Item properties did not apply");
                {
                    // #124: a gain drag is heard, commits once at the end, and Escape takes it back.
                    auto& gain = arrangement.item_panel->gain();
                    const auto stored = [&] { return state.view.project->tracks[0].regions.front().gain; };
                    const auto real = std::exchange(arrangement.item_sound.level, nullptr);
                    std::vector<std::optional<int>> heard;
                    arrangement.item_sound.level = [&](const Command* change) {
                        heard.push_back(change ? std::optional{std::get<SetRegionProperties>(*change).gain} : std::nullopt);
                    };
                    const auto before = state.view.revision;
                    gain.onDragStart();
                    gain.setValue(-9.0, juce::sendNotificationSync);
                    gain.setValue(-12.0, juce::sendNotificationSync);
                    require(state.view.revision == before && heard == std::vector<std::optional<int>>{-900, -1200}, "A gain drag is not heard");
                    gain.onDragEnd();
                    require(state.view.revision != before && stored() == -1200 && !heard.back(), "A gain drag did not commit");
                    dispatch(undo);
                    require(stored() == -600, "A gain drag took more than one step");
                    arrangement.item_panel->load();
                    const auto after = state.view.revision;
                    gain.onDragStart();
                    gain.setValue(0.0, juce::sendNotificationSync);
                    require(gain.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)) && !heard.back(), "Escape kept the previewed gain");
                    gain.onDragEnd();
                    require(state.view.revision == after && stored() == -600 && gain.getValue() == -6.0, "Escape changed the item");
                    arrangement.item_sound.level = real;
                }
                {
                    // CHOP-001: pitch and length are independent, Tape links them, and Fit to bars ends on a bar.
                    auto& panel = *arrangement.item_panel;
                    const auto now = [&] { return state.view.project->tracks[0].regions.front(); };
                    panel.pitch().setValue(3, juce::sendNotificationSync);
                    require(now().pitch == 300 && now().stretch == unit_stretch, "The pitch knob changed the length");
                    panel.length().setValue(150, juce::sendNotificationSync);
                    require(now().pitch == 300 && now().stretch == 1'500'000, "The length knob changed the pitch");
                    panel.fit.onClick();
                    const auto end = region_end(*state.view.project, now());
                    require(MeterIndex(state.view.project->meters).position(end).beat_tick <= 1, "Fit to bars missed the bar");
                    require(image(panel, folder.getChildFile("item-properties.png"), 2), "Could not capture the item properties");
                    panel.tape.setToggleState(true, juce::dontSendNotification);
                    panel.pitch().setValue(-12, juce::sendNotificationSync);
                    require(now().pitch == -1200 && now().stretch == 2'000'000, "Tape did not link pitch and length");
                    state.commit({SetRegionTimePitch{item.id, unit_stretch, 0}});
                }
                if (auto* box = arrangement.item_panel->findParentComponentOfClass<juce::CallOutBox>()) box->dismiss();
                const auto* media = find_asset(*state.view.project, item.asset);
                const TempoIndex clock(state.view.project->tempos, media->metadata.rate);
                const Tick middle{clock.tick({clock.frame(item.start).value + item.frames / 2}).value};
                state.commit({SplitAudioRegion{item.id, middle}});
                require(state.view.project->tracks[0].regions.size() == 2 && state.view.project->tracks[0].regions.back().reversed,
                        "Splitting did not keep the item properties");
                require(arrangement.heal_splits(state.view.project->tracks[0]) == 1 &&
                        state.view.project->tracks[0].regions.size() == 1 &&
                        state.view.project->tracks[0].regions.front().frames == item.frames &&
                        state.view.project->tracks[0].regions.front().offset == item.offset, "Heal splits did not rejoin the item");
                state.commit({SetRegionProperties{item.id, 0, false, false, 0}});

                // Time selection: drag in the ruler, Shift+S splits at both edges, Ctrl+Del removes the inside
                // as one undo step, and Trim keeps only the inside.
                const auto start_x = header_width + static_cast<int>(arrangement.timeline.x(item.start.value + ticks_per_quarter));
                const auto end_x = header_width + static_cast<int>(arrangement.timeline.x(item.start.value + 2 * ticks_per_quarter));
                arrangement.mouseDown(mouse(arrangement, {start_x, 10}));
                arrangement.mouseDrag(mouse(arrangement, {end_x, 10}, 1, {start_x, 10}, true));
                arrangement.mouseUp(mouse(arrangement, {end_x, 10}, 1, {start_x, 10}, true));
                require(arrangement.time_selection.has_value() && arrangement.time_selection->second.value > arrangement.time_selection->first.value,
                        "Dragging in the ruler did not make a time selection");
                const auto [selection_start, selection_end] = *arrangement.time_selection;
                state.selection.choose(drums, {}, false);
                state.publish();
                require(keyPressed(juce::KeyPress('S', juce::ModifierKeys::shiftModifier, 'S')) &&
                        state.view.project->tracks[0].regions.size() == 3, "Shift+S did not split at both edges");
                dispatch(undo);
                require(keyPressed(juce::KeyPress(juce::KeyPress::deleteKey, juce::ModifierKeys::ctrlModifier, 0)) &&
                        state.view.project->tracks[0].regions.size() == 2, "Ctrl+Del did not remove the selection contents");
                dispatch(undo);
                require(state.view.project->tracks[0].regions.size() == 1, "Deleting the selection contents was not one undo step");
                dispatch(trim_time_selection);
                const auto& trimmed = state.view.project->tracks[0].regions;
                require(trimmed.size() == 1 && trimmed.front().start == selection_start &&
                        region_end(*state.view.project, trimmed.front()) == selection_end, "Trim did not keep only the selection");
                dispatch(undo);
                // Ctrl+C copies only the part inside the selection with its properties; a paste restores them
                // in one undo step, and Ctrl+X removes the inside.
                state.commit({SetRegionProperties{item.id, -300, false, false, 0}});
                const auto ctrl = juce::ModifierKeys::ctrlModifier;
                require(keyPressed(juce::KeyPress('c', ctrl, 0)) && items.regions.size() == 1 &&
                        items.regions.front().data.frames < item.frames && items.regions.front().data.gain == -300 &&
                        state.view.project->tracks[0].regions.size() == 1, "Ctrl+C did not copy the time selection");
                require(keyPressed(juce::KeyPress('v', ctrl, 0)) && state.view.project->tracks[0].regions.size() == 2 &&
                        std::ranges::all_of(state.view.project->tracks[0].regions, [](const auto& r) { return r.gain == -300; }),
                        "Pasting the copied area did not keep its properties");
                dispatch(undo);
                require(state.view.project->tracks[0].regions.size() == 1, "Pasting was not one undo step");
                require(keyPressed(juce::KeyPress('x', ctrl, 0)) && state.view.project->tracks[0].regions.size() == 2,
                        "Ctrl+X did not cut the time selection");
                dispatch(undo);
                state.commit({SetRegionProperties{item.id, 0, false, false, 0}});
                // Ctrl+G groups the selected items; picking one selects the group; Ctrl+Shift+G ungroups.
                state.commit({SplitAudioRegion{item.id, middle}});
                const auto pieces = state.view.project->tracks[0].regions;
                state.selection.regions = {pieces[0].id, pieces[1].id};
                require(keyPressed(juce::KeyPress('g', ctrl, 0)) && state.view.project->tracks[0].regions[0].group != 0 &&
                        state.view.project->tracks[0].regions[0].group == state.view.project->tracks[0].regions[1].group,
                        "Ctrl+G did not group the selected items");
                state.selection.choose_region(state.view.project->tracks[0].id, pieces[0].id, false);
                arrangement.select_group(state.view.project->tracks[0].regions[0], true);
                require(state.selection.regions.size() == 2, "Selecting a grouped item did not select its group");
                require(keyPressed(juce::KeyPress('g', ctrl | juce::ModifierKeys::shiftModifier, 0)) &&
                        state.view.project->tracks[0].regions[0].group == 0 && state.view.project->tracks[0].regions[1].group == 0,
                        "Ctrl+Shift+G did not ungroup the items");
                dispatch(undo);
                dispatch(undo);
                dispatch(undo);
                require(state.view.project->tracks[0].regions.size() == 1, "Grouping did not undo");
                // Alt+G glues the selected items into one new item and asset as one undo step.
                state.commit({SplitAudioRegion{item.id, middle}});
                state.selection.regions = {state.view.project->tracks[0].regions[0].id, state.view.project->tracks[0].regions[1].id};
                const auto assets_before = state.view.project->assets.size();
                require(keyPressed(juce::KeyPress('g', juce::ModifierKeys::altModifier, 0)) &&
                        state.view.project->tracks[0].regions.size() == 1 && state.view.project->assets.size() == assets_before + 1 &&
                        state.view.project->tracks[0].regions[0].frames == item.frames &&
                        state.view.project->tracks[0].regions[0].asset != item.asset, "Alt+G did not glue the items");
                dispatch(undo);
                require(state.view.project->tracks[0].regions.size() == 2 && state.view.project->assets.size() == assets_before,
                        "Glue was not one undo step");
                dispatch(undo);
                require(state.view.project->tracks[0].regions.size() == 1, "Splitting before glue did not undo");
                // Normalize Items sets the take gain from the item's peak; undo resets it.
                state.selection.regions = {item.id};
                dispatch(normalize_items);
                require(state.view.project->tracks[0].regions[0].take_gain != 0 &&
                        state.view.project->tracks[0].regions[0].take_gain ==
                            normalized_take_gain(*state.view.project, state.view.project->tracks[0].regions[0]),
                        "Normalize Items did not set the take gain");
                dispatch(undo);
                require(state.view.project->tracks[0].regions[0].take_gain == 0, "Normalizing did not undo");
                // #222: a snap point keeps the accent on the grid when the item is copied and repeated.
                {
                    const auto items_now = [&]() -> const std::vector<AudioRegion>& { return state.view.project->tracks[0].regions; };
                    const auto count = items_now().size();
                    const auto revision = state.view.revision;
                    state.commit({SetRegionSnap{items_now()[0].id, items_now()[0].frames / 3}});
                    const auto accented = items_now()[0];
                    const auto place = arrangement.copy_place(accented);
                    require(place.value == arrangement.snapped(place.value), "The copy's accent is off the grid");
                    state.selection.choose_region(state.view.project->tracks[0].id, accented.id, false);
                    require(keyPressed(juce::KeyPress('d', juce::ModifierKeys::ctrlModifier, 0)) && items_now().size() == count + 1 &&
                            std::ranges::any_of(items_now(), [&](const AudioRegion& copy) {
                                return copy.id != accented.id && copy.snap == accented.snap &&
                                       std::abs(region_anchor(*state.view.project, copy).value - place.value) <= 1;
                            }), "Ctrl+D did not keep the snap point on the grid");
                    dispatch(undo);
                    RepeatPanel panel(theme, 3840, 240);
                    panel.apply = [&](const RepeatPanel::Repeat& repeat) {
                        state.commit({RepeatAudioRegion{accented.id, repeat.count, repeat.step, repeat.pitch, repeat.gain}});
                        return true;
                    };
                    panel.semitones = 1;
                    panel.repeat.onClick();
                    require(items_now().size() == count + 8 && std::ranges::any_of(items_now(), [](const AudioRegion& copy) { return copy.pitch == 800; }),
                            "Repeat did not add eight rising copies");
                    require(image(panel, run.getChildFile("repeat-item.png"), 2), "Repeat capture failed");
                    dispatch(undo);
                    require(items_now().size() == count, "Repeat was not one undo step");
                    // #223: a track that plays the item, made by whichever provider offers it.
                    const auto tracks_before = state.view.project->tracks.size();
                    require(!arrangement.item_instruments().empty(), "No instrument can play an audio item");
                    arrangement.instrument_from_item(accented, 0, false);
                    const auto& made = *std::ranges::find(state.view.project->tracks, state.selection.track, &Track::id); // The new track is selected.
                    require(state.view.project->tracks.size() == tracks_before + 1 &&
                            made.instrument.type == arrangement.item_instruments().front()->id &&
                            !made.instrument.audio_bindings.empty() && made.instrument.audio_bindings.front().asset == accented.asset,
                            "The item did not become an instrument track");
                    dispatch(undo);
                    dispatch(undo);
                    require(state.view.project->tracks.size() == tracks_before && !items_now()[0].snap && state.view.revision > revision,
                            "The new instrument was not one undo step");
                    state.selection.choose(drums, {}, false);
                    state.publish();
                }
                // Implode Items into Takes turns the pieces into one item with an alternate take; T switches takes.
                if (show_mixer) dispatch(mixer_view); // There T would switch the sound of the channel.
                state.commit({SplitAudioRegion{item.id, middle}});
                state.selection.regions = {state.view.project->tracks[0].regions[0].id, state.view.project->tracks[0].regions[1].id};
                dispatch(implode_takes);
                require(state.view.project->tracks[0].regions.size() == 1 && state.view.project->tracks[0].regions[0].takes.size() == 1,
                        "Implode Items into Takes did not make takes");
                state.selection.regions = {state.view.project->tracks[0].regions[0].id};
                require(keyPressed(juce::KeyPress('t', 0, 0)) && state.view.project->tracks[0].regions[0].take == 1,
                        "T did not switch to the next take");
                // VARIANT-002: the switch on the item does the same for that item, whatever else is selected.
                {
                    const auto current = [&]() -> const AudioRegion& { return state.view.project->tracks[0].regions[0]; };
                    require(keyPressed(juce::KeyPress('t', juce::ModifierKeys::shiftModifier, 0)) && current().take == 0,
                            "Shift+T did not switch to the previous take");
                    const auto place = arrangement.take_switch(current(), 0);
                    require(place.has_value(), "An item with takes shows no switch");
                    state.selection.choose(drums, {}, false);
                    state.publish();
                    const auto revision = state.view.revision;
                    const auto press = [&](int x) {
                        arrangement.mouseDown(mouse(arrangement, {x, place->getCentreY()}));
                        arrangement.mouseUp(mouse(arrangement, {x, place->getCentreY()}));
                    };
                    press(place->getRight() - 4);
                    require(current().take == 1 && state.view.revision == revision + 1 && state.selection.regions.contains(current().id),
                            "The arrow did not choose the next take in one step");
                    press(place->getX() + 4);
                    require(current().take == 0, "The arrow did not choose the previous take");
                    arrangement.choose_take(current().id, 1);
                    require(current().take == 1, "The take was not chosen by its place");
                    for (int i = 0; i < 4; ++i) dispatch(undo);
                    require(current().take == 1 && current().takes.size() == 1, "Take switches did not undo one by one");
                }
                dispatch(undo);
                dispatch(undo);
                dispatch(undo);
                require(state.view.project->tracks[0].regions.size() == 1 && state.view.project->tracks[0].regions[0].takes.empty(),
                        "Takes did not undo");
                require(keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)) && !arrangement.time_selection,
                        "Escape did not clear the time selection");
            }
            state.selection.choose(drums, {}, false);
            state.publish();
            dark = true;
            change_theme();
            setSize(1440, 900);
            lane_height.setSelectedId(3, juce::sendNotificationSync);
            dispatch(layout_engineer);
            require(dock_mixer && !show_mixer && mixer.isVisible() && arrangement.isVisible() && assets.isVisible(),
                    "Sound Engineer layout did not dock the mixer beside the arrangement");
            // The master bus leads the docked bank and owns an FX chain at channel 0.
            const auto* kernel = state.devices.effects().front();
            state.save(run.getChildFile("before-master.kj").getFullPathName().toWideCharPointer());
            {
                int checks{}, captures{};
                fx_session.dirty = [] { return false; };
                fx_session.differs = [&] { ++checks; return true; };
                fx_session.checkpoint = [&] { ++captures; };
                save_project_to(state.path, {});
                bool refused{};
                try { state.require_synchronized(); }
                catch (const Error& e) { refused = e.code == ErrorCode::conflict; }
                request_close([] {});
                require(refused && checks == 1 && captures == 2, "Silent effect edits escaped Save, render admission or close");
                // #245: a refusal names the plug-in, its place and the track, and an editor that cannot answer counts too.
                const EditorRecord silent{state.view.project->tracks.front().id.value, 0,
                                          state.view.project->tracks.front().instrument.type, EditorPhase::unresponsive, true};
                const auto& owner = state.view.project->tracks.front().name;
                require(state.describe_editor(silent).ends_with("the instrument of \"" + owner + "\""), "The editor's place is not named");
                try { state.refuse_editors({silent}); }
                catch (const EditorConflict& e) {
                    require(e.editors.size() == 1 && std::string_view(e.what()).find("does not respond") != std::string_view::npos,
                            "The refusal does not say that the plug-in is silent");
                }
            }
            cancelled_save_prompts = 0;
            editor_session.checkpoint = [&] {
                state.commit({AddInsert{0, std::string(kernel->id), kernel->initial}});
            };
            dispatch(new_project);
            require(*cancelled_save_prompts == 1 && state.dirty() && project_title.getText().endsWith("*"),
                    "New missed the master checkpoint or unsaved marker");
            dispatch(open_project);
            require(*cancelled_save_prompts == 2, "Open missed master-only edits");
            request_app_close([] {});
            require(*cancelled_save_prompts == 3, "Close missed master-only edits");
            cancelled_save_prompts.reset();
            dispatch(undo);
            require(!state.dirty() && !project_title.getText().endsWith("*"), "Master undo left a dirty title");
            dispatch(redo);
            require(state.view.project->master_inserts.size() == 1, "Master insert was not added");
            dispatch(go_end);
            timerCallback();
            require(arrangement.playhead == playback_extent(*state.view.project), "Go to end did not move the cursor");
            dispatch(go_start);
            timerCallback();
            require(arrangement.playhead == Tick{}, "Go to start did not move the cursor");
            require(!conductor_button.isVisible(), "The Conductor button is still shown");
            timerCallback();
            require(image(*this, run.getChildFile("layout-engineer.png"), 1), "Sound Engineer capture failed");
            {
                // UX-004: a drag from empty lane space draws a dashed rectangle and selects every item it touches,
                // across tracks, without changing the project.
                const auto revision = state.view.revision;
                std::size_t items = 0, owners = 0;
                for (const auto& t : state.view.project->tracks) {
                    items += t.clips.size() + t.regions.size();
                    owners += !t.clips.empty() || !t.regions.empty();
                }
                require(owners >= 2, "The rubber-band check needs items on two tracks");
                const juce::Point<int> from{header_width + 1, arrangement.getHeight() - 16};
                const juce::Point<int> to{arrangement.getWidth() - 4, ruler_height + 2};
                arrangement.mouseDown(mouse(arrangement, from));
                arrangement.mouseDrag(mouse(arrangement, to, 1, from, true));
                require(image(arrangement, run.getChildFile("rubber-band.png"), 1), "Rubber-band capture failed");
                arrangement.mouseUp(mouse(arrangement, to, 1, from, true));
                const auto picked = state.selection.clips.size() + state.selection.regions.size();
                require(picked >= 2 && picked <= items && state.view.revision == revision,
                        "The rubber band did not select items across tracks");
                arrangement.mouseDown(mouse(arrangement, from));
                arrangement.mouseUp(mouse(arrangement, from));
                require(state.selection.clips.empty() && state.selection.regions.empty(),
                        "A click on empty space kept the rubber-band selection");
            }
            {
                // UX-005: automation lanes sit below their track; a click in a lane adds a breakpoint through the
                // public automation operation, and hiding the lanes restores the plain layout.
                require(!arrangement.conductor && !arrangement.show_pattern_lane, "Unexpected rows above the tracks");
                const auto& first = state.view.project->tracks.front();
                const auto owner = first.id;
                require(first.automation.empty(), "The lane check expects a track without automation");
                state.commit({SetAutomation{owner.value, {}, "gain", {{{0}, -600}, {{4 * ticks_per_quarter}, 0}}}});
                dispatch(automation_lanes_view);
                require(arrangement.automation_lanes, "Automation lanes did not open");
                const auto revision = state.view.revision;
                const auto lane_y = ruler_height + arrangement.lane_height + Arrangement::band_height / 2;
                const juce::Point<int> point{header_width + 300, lane_y};
                arrangement.mouseDown(mouse(arrangement, point));
                arrangement.mouseUp(mouse(arrangement, point));
                const auto& lane = state.view.project->tracks.front().automation;
                require(state.view.revision == revision + 1 && lane.size() == 1 && lane.front().points.size() == 3,
                        "A click in the automation lane did not add one breakpoint");
                require(image(arrangement, run.getChildFile("automation-lanes.png"), 1), "Automation lane capture failed");
                {
                    // #117: Shift+drag bends a segment, and a time selection repeats its shape.
                    const auto bend = [&](juce::Point<int> at) {
                        return mouse(arrangement, at, 1, {}, false, juce::ModifierKeys::shiftModifier);
                    };
                    const juce::Point<int> from{header_width + 60, lane_y};
                    arrangement.mouseDown(bend(from));
                    arrangement.mouseDrag(bend(from.translated(0, -45)));
                    arrangement.mouseUp(bend(from.translated(0, -45)));
                    const auto points = state.view.project->tracks.front().automation.front().points;
                    require(state.view.revision == revision + 2 && points.size() == 3 && std::abs(points.front().curve) == 45,
                            "Shift+drag did not bend the automation segment");
                    require(image(arrangement, run.getChildFile("automation-curve.png"), 2), "Automation curve capture failed");
                    arrangement.repeat_automation(owner.value, {{}, "gain"}, {Tick{0}, Tick{4 * ticks_per_quarter}}, 3,
                                                  state.view.revision, state.generation);
                    const auto& repeated = state.view.project->tracks.front().automation.front().points;
                    require(state.view.revision == revision + 3 && repeated.back().at.value >= 16 * ticks_per_quarter - 1 &&
                            repeated.front() == points.front(), "The time selection did not repeat");
                    require(image(arrangement, run.getChildFile("automation-repeat.png"), 2), "Repeated automation capture failed");
                    dispatch(undo);
                    dispatch(undo);
                }
                {
                    // The master has no row: its volume lane sits below the last track and edits channel 0.
                    const auto bus = arrangement.bus_lane_of(0);
                    require(bus.has_value(), "The master automation lane is missing");
                    const auto before_master = state.view.revision;
                    arrangement.reveal_automation(0);
                    const auto at = *arrangement.bus_lane_of(0) + Arrangement::band_height / 2;
                    arrangement.mouseDown(mouse(arrangement, {header_width + 60, at}));
                    arrangement.mouseUp(mouse(arrangement, {header_width + 60, at}));
                    require(state.view.revision == before_master + 1 && state.view.project->master_automation.size() == 1,
                            "A click in the master lane did not add a breakpoint");
                    require(image(arrangement, run.getChildFile("automation-master.png"), 1), "Master lane capture failed");
                    dispatch(undo);
                    require(state.view.project->master_automation.empty(), "The master lane edit did not undo");
                    arrangement.reveal(owner);
                }
                {
                    // #80: the lane menu offers the parameters of the track's instrument, in their own units.
                    const auto base = state.view.revision;
                    state.commit({AssignInstrument{owner, "kj.sampler"}});
                    state.commit({SetAutomation{owner.value, {}, "instrument:tune", {{{0}, 0}, {{4 * ticks_per_quarter}, 12'000}}}});
                    const Arrangement::AutomationTarget tune{{}, "instrument:tune"};
                    const Arrangement::AutomationChannel channel(state.view.project->tracks.front());
                    require(arrangement.automation_label(channel, tune) == "Sampler: Transpose" &&
                            arrangement.automation_text(channel, tune, 12'000).startsWith("12"),
                            "The instrument lane has no name or unit");
                    require(image(arrangement, run.getChildFile("automation-instrument.png"), 2), "Instrument lane capture failed");
                    dispatch(undo);
                    dispatch(undo);
                    require(state.view.revision > base && state.view.project->tracks.front().automation.size() == 1,
                            "The instrument lane did not undo");
                }
                dispatch(automation_lanes_view);
                require(!arrangement.automation_lanes, "Automation lanes did not close");
                dispatch(undo);
                dispatch(undo);
                require(state.view.project->tracks.front().automation.empty(), "Automation lane edits did not undo");
            }
            {
                // UX-006: opening the Piano Roll gives it most of the height and hides the docked mixer until it closes.
                const ClipId focus{state.commit({AddClip{drums, "Focus", {}, {4 * ticks_per_quarter}}}).front()};
                state.selection.choose(drums, focus, false);
                state.selection.piano = true;
                state.publish();
                if (show_piano) dispatch(piano_view);
                dispatch(piano_view);
                require(show_piano && roll.isVisible() && !mixer.isVisible() && dock_mixer,
                        "The Piano Roll did not replace the docked mixer");
                require(roll.getHeight() >= getHeight() * 2 / 5, "The Piano Roll did not open large");
                require(image(*this, run.getChildFile("piano-focus.png"), 1), "Piano Roll focus capture failed");
                {
                    // #80: the strip below the notes draws pitch bend and controllers through the public operation.
                    const auto revision = state.view.revision;
                    const auto lanes = [&] { return state.selection.editing(*state.view.project).source->controls; };
                    state.commit({AddNote{focus, {{0}, {2 * ticks_per_quarter}, 48, 100}}});
                    roll.show_control(control_pitch_bend);
                    const auto x = [&](std::int64_t tick) { return keyboard_width + juce::roundToInt(roll.timeline.x(tick)); };
                    const auto top = roll.getHeight() - velocity_height, middle = top + velocity_height / 2;
                    const juce::Point<int> from{x(ticks_per_quarter), middle}, to{x(ticks_per_quarter), top + 6};
                    roll.mouseDown(mouse(roll, from));
                    roll.mouseDrag(mouse(roll, to, 1, from, true));
                    roll.mouseUp(mouse(roll, to, 1, from, true));
                    require(state.view.revision == revision + 2 && lanes().size() == 1 && lanes().front().points ==
                                std::vector<AutomationPoint>{{{0}, 0}, {{ticks_per_quarter}, pitch_bend_limit - 1}},
                            "Dragging in the pitch bend strip did not draw a bend from rest");
                    const juce::Point<int> low{x(2 * ticks_per_quarter), middle}, segment{x(ticks_per_quarter / 2), middle};
                    roll.mouseDown(mouse(roll, low));
                    roll.mouseUp(mouse(roll, low));
                    require(lanes().front().points.size() == 3 && lanes().front().points.back().value == 0,
                            "A click in the middle of the strip did not return the bend to rest");
                    roll.mouseDown(mouse(roll, segment, 1, {}, false, juce::ModifierKeys::shiftModifier));
                    roll.mouseDrag(mouse(roll, segment.translated(0, 30), 1, segment, true, juce::ModifierKeys::shiftModifier));
                    roll.mouseUp(mouse(roll, segment.translated(0, 30), 1, segment, true, juce::ModifierKeys::shiftModifier));
                    require(lanes().front().points.front().curve == 30, "Shift+drag did not bend the pitch bend segment");
                    require(image(*this, run.getChildFile("piano-pitch-bend.png"), 2), "Pitch bend strip capture failed");
                    roll.mouseDown(mouse(roll, low, 2));
                    roll.mouseUp(mouse(roll, low, 2));
                    require(lanes().front().points.size() == 2, "A double-click did not remove the bend point");
                    roll.controls.clear(*state.selection.editing(*state.view.project).source);
                    require(lanes().empty(), "The pitch bend lane was not cleared");
                    roll.show_control({});
                    while (state.view.revision > revision && !state.selection.editing(*state.view.project).source->notes.empty()) dispatch(undo);
                }
                dispatch(piano_view);
                require(!roll.isVisible() && mixer.isVisible(), "Closing the Piano Roll did not restore the mixer");
                state.selection.choose(drums, {}, false);
                dispatch(undo);
                state.publish();
            }
            show_fx(0);
            require(chain_panel.isVisible() && fx_chain.channel() == 0 && chain_panel.getTitle() == "FX  /  Master", "The master FX chain did not open");
            require(image(chain_panel, run.getChildFile("fx-master.png"), 1), "Master FX capture failed");
            require(chain_panel.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)) && !chain_panel.isVisible(), "Escape did not close the FX chain");
            show_fx(drums.value);
            require(chain_panel.isVisible() && chain_panel.getParentComponent() == this && !chain_panel.isOnDesktop() &&
                    panel_room().contains(chain_panel.getBounds()), "The FX chain is not a panel inside the workspace");
            require(control<juce::TextButton>(fx_chain, "Presets") && control<juce::TextButton>(instrument_editor, "Presets"),
                    "A device has no preset menu");
            require(image(chain_panel, run.getChildFile("fx-chain.png"), 1), "FX chain capture failed");
            {
                // #252: one lamp turns off the whole chain and leaves the switch of each effect alone.
                const auto before = state.view.project;
                state.commit(std::array{Command{AddInsert{drums.value, "kj.filter", 0}}, Command{AddInsert{drums.value, "kj.delay", 0}}}, state.view.revision);
                state.commit({BypassInsert{drums.value, state.view.project->tracks.front().inserts.back().id, true}});
                const auto name = juce::String(state.view.project->tracks.front().name);
                const auto kept = state.view.project->tracks.front().inserts;
                const auto off = [&] { return state.view.project->tracks.front().effects_bypass; };
                if (arrangement.item_panel) arrangement.item_panel->getParentComponent()->setVisible(false); // It covers the track headers.
                show_fx(drums.value);
                auto* chain = control<LampButton>(fx_chain, "Effects of the whole chain");
                require(chain && chain->getToggleState(), "The FX panel has no lamp for the whole chain");
                for (juce::Component* view : {static_cast<juce::Component*>(&arrangement), static_cast<juce::Component*>(&mixer)}) {
                    const auto start = state.view.revision;
                    auto* lamp = control<ChainPower>(*view, "Bypass all effects of " + name);
                    require(lamp && lamp->isVisible() && lamp->getToggleState(), "The lamp beside FX is missing");
                    lamp->onClick();
                    require(off() && !lamp->getToggleState() && !chain->getToggleState() && state.view.revision == start + 1,
                            "The lamp did not bypass the chain in one step");
                    require(state.view.project->tracks.front().inserts == kept, "The lamp changed the switch of an effect");
                    require(image(*view, run.getChildFile(view == &mixer ? "chain-off-mixer.png" : "chain-off-headers.png"), 2), "Bypassed chain capture failed");
                    require(image(chain_panel, run.getChildFile("chain-off-panel.png"), 2), "Bypassed panel capture failed");
                    lamp->onClick();
                    require(!off() && lamp->getToggleState(), "The lamp did not turn the chain on");
                }
                chain->onClick();
                require(off(), "The lamp of the FX panel did nothing");
                dispatch(undo);
                require(!off() && chain->getToggleState(), "Undo did not turn the chain on");
                show_fx(0);
                chain->onClick();
                require(state.view.project->master_effects_bypass, "The master chain has no switch");
                const auto restored = [&] { // Undo keeps the IDs that were given out.
                    return state.view.project->tracks == before->tracks && !state.view.project->master_effects_bypass;
                };
                for (int i = 0; i < 16 && !restored(); ++i) dispatch(undo);
                require(restored(), "Undo did not restore the chains");
                if (arrangement.item_panel) arrangement.item_panel->getParentComponent()->setVisible(true);
                show_fx(drums.value);
            }
            {
                // #239: a drag moves an effect in one step, a click opens it, and closing changes nothing.
                const auto before = state.view.project;
                const std::array commands{Command{AddInsert{0, "kj.compressor", 0}}, Command{AddInsert{0, "kj.filter", 0}},
                                          Command{AddInsert{0, "kj.distortion", 0}}, Command{AddInsert{0, "kj.limiter", 0}}};
                state.commit(commands, state.view.revision);
                show_fx(0);
                const auto order = [&] {
                    std::vector<SlotId> ids;
                    for (const auto& insert : state.view.project->master_inserts) ids.push_back(insert.id);
                    return ids;
                };
                const auto initial = order();
                const auto first = initial.size() - 4, last = initial.size() - 1;
                std::vector<InsertRow*> rows;
                for (auto* child : fx_chain.getChildren()) if (auto* row = dynamic_cast<InsertRow*>(child)) rows.push_back(row);
                const juce::Point<int> down{40, 12};
                const auto drag = [&](std::size_t from, std::size_t to, const std::function<void()>& before_release = {}) {
                    const auto target = down.translated(0, rows[to]->getY() - rows[from]->getY() + (to < from ? -8 : 8));
                    rows[from]->mouseDown(mouse(*rows[from], down));
                    rows[from]->mouseDrag(mouse(*rows[from], target, 1, down, true));
                    if (before_release) before_release();
                    rows[from]->mouseUp(mouse(*rows[from], target, 1, down, true));
                };
                const auto revision = state.view.revision;
                drag(last, first, [&] {
                    require(image(*this, run.getChildFile("fx-drag.png"), 1), "FX drag capture failed");
                });
                auto expected = initial;
                std::rotate(expected.begin() + static_cast<std::ptrdiff_t>(first), expected.end() - 1, expected.end());
                require(order() == expected && state.view.revision == revision + 1, "Dragging the last effect did not move it first in one step");
                require(!fx_session.phase, "Dragging an effect opened it");
                dispatch(undo);
                require(order() == initial, "One undo did not restore the order");
                const auto still = state.view.revision;
                drag(first, last, [&] {
                    require(fx_chain.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)) && chain_panel.isVisible(),
                            "Escape did not cancel only the drag");
                });
                drag(first, first);
                require(state.view.revision == still && order() == initial, "A cancelled drag or a drop in place changed the project");
                drag(first, last, [&] { state.commit({RemoveInsert{0, initial[first + 1]}}); });
                require(state.view.revision == still + 1, "A drag went on after the chain changed");
                dispatch(undo);
                require(fx_chain.keyPressed(juce::KeyPress(juce::KeyPress::upKey, juce::ModifierKeys::altModifier, 0)), "Alt+Up is missing");
                require(state.view.revision == still + 3, "Alt+Up did not move the selected effect");
                dispatch(undo);
                {
                    // #244: the row shows the label, and says when the settings changed after it was written.
                    const auto& tag = rows[first]->tag;
                    require(tag.shown.isEmpty(), "An effect without a label shows one");
                    state.commit({SetInsertLabel{0, initial[first], "Vocal chain"}});
                    require(tag.shown == "Vocal chain" && !tag.outdated, "The FX chain does not show a new label");
                    require(image(chain_panel, run.getChildFile("fx-label.png"), 1), "FX label capture failed");
                    state.commit({SetInsertParameter{0, initial[first], "threshold", -30.0}});
                    require(tag.outdated && rows[first]->getTooltip().contains("may be out of date"), "The FX chain does not mark an old label");
                    require(image(chain_panel, run.getChildFile("fx-label-old.png"), 1), "FX old label capture failed");
                    dispatch(undo);
                    require(!tag.outdated, "Undo did not make the label current again");
                    dispatch(undo);
                    require(tag.shown.isEmpty(), "Undo did not remove the label");
                }

                const auto kept = state.view.revision;
                rows[first]->onClick();
                require(fx_session.phase && fx_slot == initial[first] && effect_panel.isVisible() && effect_panel.getTitle() == "Compressor  /  Master",
                        "One click did not open the effect");
                require(panel_room().contains(effect_panel.getBounds()) && !effect_panel.isOnDesktop(), "The effect panel is not inside the workspace");
                require(image(*this, run.getChildFile("fx-panels.png"), 1), "FX panels capture failed");
                rows[first]->onClick();
                require(effect_panel.isVisible() && fx_slot == initial[first], "A second click closed the effect");
                const auto corner = effect_panel.getPosition();
                effect_panel.mouseDown(mouse(effect_panel, {60, 10}));
                effect_panel.mouseDrag(mouse(effect_panel, {80, 50}, 1, {60, 10}, true));
                require(effect_panel.getPosition() != corner && panel_room().contains(effect_panel.getBounds()), "The effect panel did not move");
                require(effect_panel.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)) &&
                        !effect_panel.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)), "The panel passes the wrong keys to the workspace");
                const auto size = getBounds();
                setSize(850, 600);
                require(panel_room().contains(effect_panel.getBounds()) && panel_room().contains(chain_panel.getBounds()),
                        "A small window left a panel out of reach");
                require(image(*this, run.getChildFile("fx-panels-small.png"), 1), "Small FX panels capture failed");
                setSize(size.getWidth(), size.getHeight());
                const auto close = [](PanelFrame& panel) {
                    auto* button = control<CloseButton>(panel, "Close panel");
                    require(button && button->getWantsKeyboardFocus(), "A panel has no X");
                    button->onClick();
                };
                close(effect_panel);
                require(!effect_panel.isVisible() && !fx_session.phase && chain_panel.isVisible(), "The X of the effect did not close only the effect");
                close(chain_panel);
                require(!chain_panel.isVisible() && state.view.revision == kept, "The X of the chain did not close it, or changed the project");
                for (int i = 0; i < 4 && state.view.project->master_inserts != before->master_inserts; ++i) dispatch(undo);
                require(state.view.project->master_inserts == before->master_inserts, "The chain edits did not undo");
            }
            {
                // #101: a native effect opens a panel of knobs in real units, and each edit is one public command.
                const auto before = state.view.project;
                state.commit({AddInsert{drums.value, "kj.filter", 0}});
                const auto slot = state.view.project->tracks.front().inserts.back().id;
                state.commit({SetAutomation{drums.value, slot, "frequency", {{{0}, 200'000}, {{3840}, 8'000'000}}}});
                state.publish();
                require(fx_chain.has_editor("kj.filter"), "A native effect has no editor");
                show_fx_editor(drums.value, slot);
                require(effect_panel.isVisible(), "The native effect editor did not open");
                auto* cutoff = control<juce::Slider>(effect_panel, "Frequency");
                auto* response = control<juce::ComboBox>(effect_panel, "Response");
                require(cutoff && response && cutoff->getTextFromValue(1500) == "1.50 kHz", "The effect controls are missing");
                require(std::abs(cutoff->valueToProportionOfLength(std::sqrt(20.0 * 20000.0)) - 0.5) < 1e-6,
                        "The frequency knob is not logarithmic");
                const auto revision = state.view.revision;
                cutoff->setValue(cutoff->getValueFromText("120hz"), juce::sendNotificationSync);
                response->setSelectedId(3, juce::sendNotificationSync);
                const auto& device = state.view.project->tracks.front().inserts.back().state;
                require(state.view.revision == revision + 2 && std::get<double>(*device_value(device, "frequency")) == 120.0 &&
                        std::get<std::int32_t>(*device_value(device, "mode")) == 2, "The effect panel did not commit its edits");
                require(image(*effect_panel.content(), run.getChildFile("effect-editor.png"), 2),
                        "Effect editor capture failed");
                dispatch(automation_lanes_view);
                require(image(arrangement, run.getChildFile("effect-automation.png"), 2), "Effect automation capture failed");
                dispatch(automation_lanes_view);
                dispatch(undo);
                require(cutoff->getValue() == 120.0 && response->getSelectedId() == 1, "Undo did not refresh the effect panel");
                close_fx_editor();
                for (int i = 0; i < 3; ++i) dispatch(undo);
                {
                    // #117: drawing across the steps of a bank commits once, and 32 steps widen the panel.
                    state.commit({AddInsert{drums.value, "kj.step-gate", 0}});
                    show_fx_editor(drums.value, state.view.project->tracks.front().inserts.back().id);
                    auto* bank = control<StepBank>(effect_panel, "Level steps");
                    require(bank && bank->shown() == 16, "The step gate does not show 16 steps");
                    const auto revision = state.view.revision;
                    bank->mouseDown(mouse(*bank, {13, 30}));
                    bank->mouseDrag(mouse(*bank, {13 + 7 * StepBank::step_width, 85}));
                    bank->mouseUp(mouse(*bank, {13 + 7 * StepBank::step_width, 85}));
                    const auto level = [&](const char* id) {
                        return std::get<double>(*device_value(state.view.project->tracks.front().inserts.back().state, id));
                    };
                    require(state.view.revision == revision + 1 && level("level-1") > level("level-4") &&
                            level("level-4") > level("level-8") && level("level-9") == 100, "The drawn steps were not committed together");
                    require(image(*effect_panel.content(), run.getChildFile("step-gate.png"), 2), "Step gate capture failed");
                    auto* count = control<juce::ComboBox>(effect_panel, "Steps");
                    require(count, "The step count is missing");
                    count->setSelectedId(2, juce::sendNotificationSync);
                    require(bank->shown() == 32 && effect_panel.content()->getWidth() >= 32 * StepBank::step_width,
                            "32 steps did not fit the panel");
                    close_fx_editor();
                    for (int i = 0; i < 3; ++i) dispatch(undo);
                }
                {
                    // #81: the sidechain panel offers the other channels, and Pre/Post commits the tap.
                    const auto kick = state.view.project->tracks.at(1).id.value;
                    state.commit({AddInsert{drums.value, "kj.compressor", 0}});
                    show_fx_editor(drums.value, state.view.project->tracks.front().inserts.back().id);
                    const auto key = [&] { return state.view.project->tracks.front().inserts.back().key; };
                    auto* source = control<juce::ComboBox>(effect_panel, "Sidechain source");
                    auto* pre = control<juce::Button>(effect_panel, "PRE");
                    auto* post = control<juce::Button>(effect_panel, "POST");
                    require(source && pre && post && !pre->isEnabled() && source->getSelectedId() == 1 &&
                            source->getItemText(1) == juce::String::fromUTF8(state.view.project->tracks.at(1).name.c_str()),
                            "The sidechain panel is incomplete");
                    source->setSelectedId(2, juce::sendNotificationSync);
                    require(key() == InsertKey{kick, false} && post->getToggleState(), "The sidechain source was not committed");
                    pre->onClick();
                    require(key() == InsertKey{kick, true} && pre->getToggleState() && !post->getToggleState(),
                            "The Pre tap was not committed");
                    require(image(*effect_panel.content(), run.getChildFile("sidechain.png"), 2), "Sidechain capture failed");
                    dispatch(undo);
                    require(post->getToggleState(), "Undo did not refresh the sidechain panel");
                    close_fx_editor();
                    for (int i = 0; i < 2; ++i) dispatch(undo);
                }
                // Every native effect with parameters opens a panel that fits its controls.
                for (const auto* provider : state.devices.processor_effects()) {
                    if (!fx_chain.has_editor(provider->id)) continue;
                    state.commit({AddInsert{drums.value, std::string(provider->id), 0}});
                    show_fx_editor(drums.value, state.view.project->tracks.front().inserts.back().id);
                    require(effect_panel.isVisible(), "An effect editor did not open");
                    require(image(*effect_panel.content(),
                                  run.getChildFile("effect-" + juce::String(std::string(provider->id)) + ".png"), 1),
                            "An effect editor capture failed");
                    close_fx_editor();
                    dispatch(undo);
                }
                require(state.view.project->tracks.front().inserts == before->tracks.front().inserts, "The effect edits did not undo");
            }
            dispatch(layout_producer);
            require(!dock_mixer && show_rack && show_patterns && !mixer.isVisible(), "Producer layout did not apply");
            require(image(*this, run.getChildFile("layout-producer.png"), 1), "Producer capture failed");
            rack.cancel();
            show_rack = false;
            show_patterns = false;
            dispatch(mixer_dock);
            require(dock_mixer && mixer.isVisible(), "Ctrl+M dock did not open");
            for (int i = 0; i < 6; ++i) arrange_zoom_in.onClick();
            resized();
            require(image(*this, run.getChildFile("waveform-zoomed.png"), 1), "Zoomed waveform capture failed");
            arrangement.playhead = Tick{ticks_per_quarter};
            const auto cursor = arrangement.timeline.x(arrangement.playhead.value);
            arrangement.zoom_at_cursor(1.5);
            require(std::abs(arrangement.timeline.x(arrangement.playhead.value) - cursor) < 1.0f,
                    "Zoom did not keep the play cursor in place");
            arrangement.zoom_at_cursor(1 / 1.5);
            arrangement.playhead = Tick{};
            dispatch(mixer_dock);
            require(!dock_mixer && !mixer.isVisible(), "Ctrl+M dock did not close");
        }
        run.getChildFile("workflow.txt").replaceWithText(
            "PASS: instruments, fader drag, pan, mute, solo, master, GUI/API parity, undo/redo, save/reopen, "
            "group dirty state and close guard, stereo export.\n" + hardware);
        return true;
    } catch (const std::exception& e) {
        std::cerr << "Production workspace: " << e.what() << '\n';
        run.getChildFile("workflow.txt").replaceWithText("FAIL: " + juce::String(e.what()));
        return false;
    }
}

// #140: the title follows the file, and projects and folders are remembered across starts.
void Workspace::verify_project_files(const juce::File& run) {
    const auto settings = run.getChildFile("files.settings"), songs = run.getChildFile("Songs"), file = songs.getChildFile("Song.kj");
    require(songs.createDirectory().wasOk(), "Cannot create the project folder");
    using Kind = RecentFiles::Kind;
    juce::String shown;
    {
        juce::PropertiesFile prefs(settings, juce::PropertiesFile::Options{});
        Workspace host(state.devices, &prefs, true);
        host.title_changed = [&](juce::String title) { shown = std::move(title); };
        host.refresh();
        require(shown == "Untitled | KJ" && host.project_title.getText() == "Untitled" && host.recent.projects().isEmpty(),
                "A new project is not untitled");
        host.save_project_to(file_path(file), {});
        require(shown == "Song | KJ" && host.project_title.getText() == "Song" &&
                    host.project_title.getTooltip() == file.getFullPathName(), "Saving did not show the file name");
        host.dispatch(add_track);
        require(shown == "Song * | KJ", "The unsaved mark is missing");
        host.dispatch(save);
        require(!host.chooser && !host.state.dirty(), "A second save asked for a destination");
        host.save_project_to(file_path(songs.getChildFile("Other.kj")), {});
        require(host.recent.projects().size() == 2 && host.recent.projects()[1] == file.getFullPathName(), "The recent order is wrong");
        host.scripted_replace = 1;
        host.dispatch(new_project);
        require(shown == "Untitled | KJ" && host.recent.start(Kind::projects, host.state.path) == songs,
                "A new project forgot the last folder");
    }
    juce::PropertiesFile prefs(settings, juce::PropertiesFile::Options{});
    Workspace host(state.devices, &prefs, true);
    host.title_changed = [&](juce::String title) { shown = std::move(title); };
    require(host.recent.projects().size() == 2 && host.recent.start(Kind::projects, {}) == songs, "A restart lost the recent projects");
    require(host.load(file) && shown == "Song | KJ" && host.recent.projects()[0] == file.getFullPathName(), "Reopening lost the name");
    require(host.recent.start(Kind::imports, host.state.path) == songs, "An import does not start beside the project");

    // A project of an older format also saves to its own file, and the original stays beside it.
    const auto older = songs.getChildFile("Older.kj"), kept = songs.getChildFile("Older.kj.format-23.bak");
    require(juce::File(juce::String::fromUTF8(KJ_TEST_FIXTURES)).getChildFile("lantern-crossing-v23.kj").copyFileTo(older),
            "Cannot copy the older project");
    const auto original = older.loadFileAsString();
    require(host.load(older), "The older project did not open");
    host.dispatch(add_track);
    host.dispatch(save);
    require(!host.chooser && !host.state.dirty() && older.loadFileAsString() != original, "Saving an older project asked for a destination");
    require(kept.loadFileAsString() == original, "Saving an older project lost the original");
    require(host.load(file) && host.recent.projects().size() == 3, "The first project did not open again");
    host.recent.clear();
    host.recent.add(songs.getChildFile("Other.kj"));
    host.recent.add(file);

    const auto open = host.state.view.project;
    require(songs.getChildFile("Other.kj").deleteFile(), "Cannot remove the other project");
    host.dispatch(recent_project + 1);
    require(host.state.view.project == open && host.recent.projects().size() == 2, "A missing project changed the open one");
    juce::ModalComponentManager::getInstance()->cancelAllModalComponents();
    host.dispatch(clear_recent);
    require(host.recent.projects().isEmpty() && prefs.getValue("recentProjects").isEmpty(), "The recent list was not cleared");
}

namespace {
// An audio system without hardware. The device called Broken never opens.
class FakeDevice final : public juce::AudioIODevice {
public:
    FakeDevice(const juce::String& name, const juce::String& type) : AudioIODevice(name, type) {}
    juce::StringArray getOutputChannelNames() override { return {"Left", "Right", "Phones L", "Phones R"}; }
    juce::StringArray getInputChannelNames() override { return {}; }
    juce::Array<double> getAvailableSampleRates() override { return {44'100.0, 48'000.0, 96'000.0}; }
    juce::Array<int> getAvailableBufferSizes() override { return {128, 256, 512}; }
    int getDefaultBufferSize() override { return 256; }
    juce::String open(const juce::BigInteger&, const juce::BigInteger& outputs, double rate, int size) override {
        if (getName() == "Broken") return "The device is in use";
        active = outputs;
        frequency = rate;
        block = size;
        opened = true;
        return {};
    }
    void close() override { opened = false; }
    bool isOpen() override { return opened; }
    void start(juce::AudioIODeviceCallback* target) override { callback = target; if (callback) callback->audioDeviceAboutToStart(this); }
    void stop() override { if (auto* old = std::exchange(callback, nullptr)) old->audioDeviceStopped(); }
    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return block; }
    double getCurrentSampleRate() override { return frequency; }
    int getCurrentBitDepth() override { return 24; }
    juce::BigInteger getActiveOutputChannels() const override { return active; }
    juce::BigInteger getActiveInputChannels() const override { return {}; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }

private:
    juce::BigInteger active;
    juce::AudioIODeviceCallback* callback{};
    double frequency{48'000};
    int block{256};
    bool opened{};
};

class FakeSystem final : public juce::AudioIODeviceType {
public:
    FakeSystem(const juce::String& name, juce::StringArray outputs) : AudioIODeviceType(name), devices(std::move(outputs)) {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames(bool input) const override { return input ? juce::StringArray{} : devices; }
    int getDefaultDeviceIndex(bool) const override { return 0; }
    int getIndexOfDevice(juce::AudioIODevice* device, bool) const override { return device ? devices.indexOf(device->getName()) : -1; }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice(const juce::String& output, const juce::String&) override {
        return devices.contains(output) ? new FakeDevice(output, getTypeName()) : nullptr;
    }

private:
    juce::StringArray devices;
};
} // namespace

// The Agents section with clients that a verification run cannot connect.
void verify_agent_settings(const juce::File& run) {
    Theme theme;
    theme.apply(true);
    bool access = true, at_start = false, alerts = true;
    std::vector<AgentSettings::Client> clients;
    std::vector<std::unique_ptr<SettingsSection>> pages;
    pages.push_back(std::make_unique<AgentSettings>(theme, AgentSettings::Link{
        [&] { return access; }, [&] { return at_start; }, [&] { return alerts; },
        [] { return juce::String("No alert sent yet"); }, [&] { return clients; },
        [&](bool value) { access = value; }, [&](bool value) { at_start = value; }, [&](bool value) { alerts = value; },
        [&] { clients.clear(); }, [&] { at_start = false; alerts = true; }}));
    SettingsPanel panel(theme, std::move(pages));
    panel.setLookAndFeel(&theme);
    panel.show("Agents");
    auto* revoke = control<juce::Button>(panel, "Revoke All");
    auto* start = control<juce::Button>(panel, "Local access when KJ starts");
    require(revoke && !revoke->isEnabled() && start && !start->getToggleState(), "Agents starts with wrong values");
    const auto height = panel.current().getHeight();
    clients = {{"Claude Code - Allow All", "Read musical material, Edit musical material and use shared undo, Control playback"},
               {"Codex", "Read musical material"}};
    start->setToggleState(true, juce::sendNotificationSync);
    panel.sync();
    require(at_start && revoke->isEnabled() && panel.current().getHeight() > height, "The connected clients are not listed");
    require(image(panel, run.getChildFile("settings-agents.png"), 2.0f), "Cannot capture Agents");
    theme.apply(false);
    panel.apply_theme();
    require(image(panel, run.getChildFile("settings-agents-light.png"), 2.0f), "Cannot capture the light Agents");
    revoke->onClick();
    panel.sync();
    require(clients.empty() && !revoke->isEnabled() && panel.current().getHeight() == height && access, "Revoking did not clear the list");
    panel.setLookAndFeel(nullptr);
}

// #171: the Settings window, the menus and the toolbar show one value, which survives a restart.
void Workspace::verify_settings(const juce::File& run) {
    const auto file = run.getChildFile("window.settings");
    const auto start = [&](juce::PropertiesFile& prefs) {
        auto host = std::make_unique<Workspace>(state.devices, &prefs, true);
        host->setSize(1280, 800);
        return host;
    };
    const auto click = [](Workspace& host, const char* name) {
        auto* button = control<juce::Button>(*host.settings_panel, name);
        require(button && button->isEnabled(), "A setting is missing or disabled");
        button->setToggleState(!button->getToggleState(), juce::sendNotificationSync);
    };
    const auto lit = [](Workspace& host, const char* name) {
        auto* button = control<juce::Button>(*host.settings_panel, name);
        return button && button->getToggleState();
    };
    {
        juce::PropertiesFile prefs(file, juce::PropertiesFile::Options{});
        const auto host = start(prefs);
        const auto project = host->state.view.project;
        host->settings_section = "Appearance"; // Keeps this test away from real audio devices.
        require(host->keyPressed(juce::KeyPress(',', juce::ModifierKeys::ctrlModifier, ',')) && host->settings_panel,
                "Ctrl+comma did not open Settings");
        auto& panel = *host->settings_panel;
        require(!host->transport.attempted_open(), "Settings opened the audio device for another section");
        require(lit(*host, "DARK") && !lit(*host, "PRODUCER") && !lit(*host, "SOUND ENGINEER"), "Appearance shows wrong values");
        require(image(panel, run.getChildFile("settings-appearance.png"), 2.0f), "Cannot capture Appearance");
        click(*host, "LIGHT");
        require(!host->dark && lit(*host, "LIGHT") && !lit(*host, "DARK"), "The light theme was not applied");
        host->dispatch(dark_theme);
        panel.sync();
        require(host->dark && lit(*host, "DARK"), "The window missed a theme change in the menu");
        click(*host, "SOUND ENGINEER");
        require(host->dock_mixer && host->show_assets && host->layout_choice.getSelectedId() == 2, "The layout was not applied");
        host->dispatch(layout_producer);
        panel.sync();
        require(lit(*host, "PRODUCER") && !lit(*host, "SOUND ENGINEER"), "The window missed a layout change in the menu");

        panel.show("Editing");
        require(host->settings_section == "Editing" && lit(*host, "1/16") && !lit(*host, "Instrument mode") &&
                    !lit(*host, "Previews follow automation"), "Editing shows wrong values");
        for (const auto* name : {"1/8T", "Instrument mode", "Previews follow automation"}) click(*host, name);
        require(host->snap.getSelectedId() == 7 && host->arrangement.snap == ticks_per_quarter / 3 && host->roll.typing_keyboard &&
                    host->keys_button.getToggleState() && host->transport.auditions_follow_automation(), "Editing was not applied");
        host->dispatch(toggle_snap);
        panel.sync();
        require(lit(*host, "OFF") && !lit(*host, "1/8T"), "The window missed a snap change");
        host->dispatch(toggle_snap);
        host->dispatch(preview_automation);
        panel.sync();
        require(lit(*host, "1/8T") && !lit(*host, "Previews follow automation"), "The window missed an editing change");
        host->dispatch(preview_automation);

        // Restoring one section leaves the others unchanged.
        click(*host, "Restore Defaults");
        require(host->snap.getSelectedId() == 1 && !host->roll.typing_keyboard && !host->transport.auditions_follow_automation() &&
                    host->layout_choice.getSelectedId() == 1 && host->show_rack, "Restoring Editing went wrong");
        host->dispatch(dark_theme);
        click(*host, "BAR");
        panel.show("Appearance");
        click(*host, "Restore Defaults");
        require(host->dark && !host->show_rack && !host->show_patterns && host->layout_choice.getSelectedId() == 0 &&
                    host->snap.getSelectedId() == 4, "Restoring Appearance went wrong");

        auto* search = control<juce::TextEditor>(panel, "Search settings");
        auto* rows = control<juce::ListBox>(panel, "Settings sections");
#ifdef _WIN32
        constexpr int section_count = 6; // Agents reach KJ only on Windows.
#else
        constexpr int section_count = 5;
#endif
        require(search && rows && rows->getListBoxModel()->getNumRows() == section_count, "The sections or the search are missing");
        const auto type = [&](const char* words) {
            search->setText(words, false);
            search->onTextChange();
            return rows->getListBoxModel()->getNumRows();
        };
        require(type("latency") == 3 && rows->getListBoxModel()->getNameForRow(0) == "Buffer size, Audio" &&
                rows->getListBoxModel()->getNameForRow(1) == "Recording offset, Audio" &&
                rows->getListBoxModel()->getNameForRow(2) == "MIDI outputs, MIDI", "Search missed a latency setting");
        require(type("midi outputs") == 1, "Search missed MIDI outputs");
        search->onReturnKey();
        require(panel.current().getName() == "MIDI" && !host->transport.attempted_open(), "Browsing MIDI outputs opened audio");
        require(type("clock") == 1 && rows->getListBoxModel()->getNameForRow(0) == "MIDI outputs, MIDI", "Search missed Send clock");
        // A saved pre-clock entry is shown without consulting any real port.
        juce::XmlElement old_outputs("outputs");
        auto* saved = old_outputs.createNewChildElement("port");
        saved->setAttribute("id", "test");
        saved->setAttribute("name", "Test output");
        saved->setAttribute("enabled", false);
        saved->setAttribute("offset", 17);
        prefs.setValue("midiOutputs", &old_outputs);
        host->transport.midi.outputs.verify_start(&prefs);
        host->transport.midi.outputs.sync(project);
        auto& output_rows = host->transport.midi.outputs.rows;
        const auto find_test_output = [&] { return std::ranges::find(output_rows, std::string("test"), &MidiOutputs::Row::id); };
        require(find_test_output() != output_rows.end() && !find_test_output()->clock &&
                    find_test_output()->offset == 17, "An old output setting did not default clock to off");
        panel.sync();
        require(!lit(*host, "Send clock for Test output"), "Send clock starts enabled");
        click(*host, "Send clock for Test output");
        {
            const auto xml = prefs.getXmlValue("midiOutputs");
            const auto* entry = xml ? xml->getChildByAttribute("id", "test") : nullptr;
            require(entry && entry->getBoolAttribute("clock") && entry->getIntAttribute("offset") == 17 &&
                        !entry->getBoolAttribute("enabled"), "Changing clock lost other output settings");
        }
        auto* midi_offset = control<juce::Slider>(panel, "MIDI output offset for Test output");
        require(midi_offset != nullptr, "MIDI output offset is missing");
        midi_offset->setValue(23, juce::sendNotificationSync);
        click(*host, "Out: Test output");
        {
            const auto xml = prefs.getXmlValue("midiOutputs");
            const auto* entry = xml ? xml->getChildByAttribute("id", "test") : nullptr;
            require(entry && entry->getBoolAttribute("clock") && entry->getIntAttribute("offset") == 23 &&
                        entry->getBoolAttribute("enabled"), "Changing output or offset lost Send clock");
        }
        {
            MidiOutputs reopened;
            reopened.verify_start(&prefs);
            reopened.sync(project);
            const auto find_reopened = [&] { return std::ranges::find(reopened.rows, std::string("test"), &MidiOutputs::Row::id); };
            require(find_reopened() != reopened.rows.end() && find_reopened()->clock && find_reopened()->enabled &&
                        find_reopened()->offset == 23, "Send clock was not restored");
        }
        click(*host, "Restore Defaults");
        {
            const auto xml = prefs.getXmlValue("midiOutputs");
            const auto* entry = xml ? xml->getChildByAttribute("id", "test") : nullptr;
            require(entry && !entry->getBoolAttribute("clock") && entry->getIntAttribute("offset") == 0,
                    "Restoring MIDI defaults did not turn clock off");
        }
        require(type("midi inputs") == 1, "Search missed MIDI inputs");
        search->onReturnKey();
        require(panel.current().getName() == "MIDI" && !host->transport.attempted_open(), "Browsing MIDI opened audio");
        require(type("follow autom") == 1, "Search missed the previews");
        search->onReturnKey();
        require(panel.current().getName() == "Editing" && !host->transport.attempted_open(), "Search did not open its section");
        require(image(panel, run.getChildFile("settings-search.png"), 2.0f), "Cannot capture the search");
        require(type("nothing like this") == 0, "Search found a missing setting");
        require(type("") == section_count, "Clearing the search lost the sections");
        // The least window still reaches every control.
        panel.setSize(SettingsPanel::least_width, SettingsPanel::least_height);
        auto* view = panel.current().findParentComponentOfClass<juce::Viewport>();
        require(view && panel.current().getHeight() > view->getHeight() && panel.current().getWidth() >= 540, "A small window does not scroll");
        panel.setSize(SettingsPanel::panel_width, SettingsPanel::panel_height);
        for (const auto* name : {"LIGHT", "SOUND ENGINEER"}) { panel.show("Appearance"); click(*host, name); }
        require(image(panel, run.getChildFile("settings-light.png"), 2.0f), "Cannot capture the light theme");
        panel.show("Editing");
        for (const auto* name : {"1/4", "Instrument mode", "Previews follow automation"}) click(*host, name);
        require(image(panel, run.getChildFile("settings-editing.png"), 2.0f), "Cannot capture Editing");
        panel.show("Projects");
        require(lit(*host, "NEW PROJECT") && !lit(*host, "LAST PROJECT") && !host->opens_last(), "KJ does not start with a new project");
        click(*host, "LAST PROJECT");
        require(host->opens_last() && lit(*host, "LAST PROJECT") && !lit(*host, "NEW PROJECT"), "The project at the start was not chosen");
        require(lit(*host, "2 MIN") && host->autosave_minutes == 2, "Autosave does not start at two minutes");
        click(*host, "5 MIN");
        require(host->projects_folder().getFileName() == "KJ Projects", "New projects have no folder of their own");
        host->set_projects_folder(run.getChildFile("Songs"));
        panel.sync();
        require(image(panel, run.getChildFile("settings-projects.png"), 2.0f), "Cannot capture Projects");
#ifdef _WIN32
        panel.show("Agents");
        require(!host->live.enabled() && !lit(*host, "Local access") && !lit(*host, "Local access when KJ starts") &&
                    lit(*host, "System notifications"), "Agents shows wrong values");
        host->start_live();
        require(!host->live.enabled(), "Local access started without the musician's choice");
        for (const auto* name : {"Local access when KJ starts", "System notifications", "Local access"}) click(*host, name);
        require(host->live.enabled() && !host->notifications.is_enabled(), "Agents was not applied");
        host->dispatch(system_notifications);
        host->dispatch(live_disable);
        panel.sync();
        require(lit(*host, "System notifications") && !lit(*host, "Local access"), "The window missed a change in the Session menu");
        host->dispatch(live_enable);
        click(*host, "Restore Defaults");
        require(host->live.enabled() && !lit(*host, "Local access when KJ starts") && host->opens_last(),
                "Restoring Agents ended the access of now or changed another section");
        for (const auto* name : {"Local access when KJ starts", "System notifications"}) click(*host, name);
#endif
        require(host->state.view.project == project && !host->state.dirty() && !host->state.history_available(false),
                "A setting changed the project");
    }
    {
        juce::PropertiesFile prefs(file, juce::PropertiesFile::Options{});
        const auto host = start(prefs);
        require(!host->dark && host->dock_mixer && host->layout_choice.getSelectedId() == 2 && host->snap.getSelectedId() == 3 &&
                    !host->roll.typing_keyboard && host->transport.auditions_follow_automation() && host->autosave_minutes == 5 &&
                    host->projects_folder() == run.getChildFile("Songs") && host->opens_last(),
                "A restart lost the settings");
#ifdef _WIN32
        require(!host->live.enabled() && !host->notifications.is_enabled(), "A restart lost the notifications setting");
        host->start_live();
        require(host->live.enabled() && host->live.connections().empty(), "Local access did not start with KJ");
        host->stop_live();
#endif
        for (const auto* key : {"darkTheme", "workspaceLayout", "browserWidth", "audioDevice"}) prefs.setValue(key, "damaged");
        prefs.setValue("snapRestore", 99);
    }
    {
        // The destructor above wrote its own values, so damage the file once more before the start.
        juce::PropertiesFile prefs(file, juce::PropertiesFile::Options{});
        for (const auto* key : {"darkTheme", "workspaceLayout", "browserWidth", "audioDevice", "openLastProject", "localAccessAtStart"})
            prefs.setValue(key, "damaged");
        prefs.setValue("snap", 99);
        const auto host = start(prefs);
        require(host->dark && host->layout_choice.getSelectedId() == 0 &&
                    host->browser_width == default_browser_width && host->snap.getSelectedId() == 1, "A damaged value did not fall back");
        require(host->dock_mixer && host->transport.auditions_follow_automation(), "A damaged value changed a sound one");
        host->start_live();
        require(!host->opens_last(), "A damaged value opens the last project");
#ifdef _WIN32
        require(!host->live.enabled(), "A damaged value gave local access");
#endif
    }
    require(file.replaceWithText("<PROPERTIES><VALUE name="), "Cannot damage the settings file");
    juce::PropertiesFile prefs(file, juce::PropertiesFile::Options{});
    const auto host = start(prefs);
    require(host->dark && host->snap.getSelectedId() == 1, "KJ did not start with a damaged settings file");
}

// #254: with the instrument mode on, the note keys play the selected track wherever the focus is.
void Workspace::verify_instrument_mode(const juce::File& run) {
    Workspace host(state.devices, nullptr, true);
    host.setSize(1280, 800);
    auto& model = host.state;
    const auto made = model.commit({AddTrack{"Lead"}, AddTrack{"Bass"}, AddTrack{"Voice"}});
    const TrackId lead{made[0]}, bass{made[1]}, voice{made[2]};
    model.commit({RemoveInstrument{voice}, AssignInstrument{lead, "kj.poly-synth"}});
    const ClipId clip{model.commit({AddClip{lead, "Riff", {}, {4 * 960}}}).front()};
    model.commit({AddSourceNote{locate(*model.view.project, clip).source->id, {{100}, {240}, 60, 100}}}); // Off the grid, so Quantize would move it.

    // Sends a key the way a window does: its first reader, then the focused component and its parents.
    const auto send = [&](juce::Component& focused, const juce::KeyPress& key) {
        host.key_watch.follow(&focused);
        for (juce::Component* target = &focused; target; target = target->getParentComponent()) {
            if (host.key_watch.watches(target) && host.key_watch.keyPressed(key, target)) return true;
            if (target->keyPressed(key)) return true;
        }
        return false;
    };
    const auto letter = [](char key) { return juce::KeyPress(key, juce::ModifierKeys(), key); };
    std::vector<unsigned> heard, ended;
    const auto real_key = host.roll.live_key;
    host.roll.live_key = [&](unsigned pitch, unsigned velocity) { (velocity ? heard : ended).push_back(pitch); };

    // Everything that a shortcut on a note key could change.
    const auto layout = [&] {
        return std::tuple{host.show_mixer, host.dock_mixer, host.show_rack, host.show_patterns, host.show_piano, host.arrangement.automation,
                          host.properties_popup != nullptr, model.view.revision};
    };
    const auto plays_everywhere = [&](juce::Component& focused, const char* place) {
        const auto before = layout();
        for (const auto& [key, pitch] : {std::pair{'z', 48u}, {'s', 49u}, {'i', 72u}, {'t', 67u}, {'q', 60u}, {'r', 65u}}) {
            heard.clear();
            ended.clear();
            require(send(focused, letter(key)) && heard == std::vector{pitch}, place);
            host.roll.release_key(key);
            require(ended == heard, place);
        }
        heard.clear();
        require(send(focused, letter('a')) && heard.empty() && layout() == before, place);
        require(send(focused, juce::KeyPress(juce::KeyPress::pageUpKey)) && host.roll.keyboard_base == 60 &&
                send(focused, juce::KeyPress(juce::KeyPress::pageDownKey)) && host.roll.keyboard_base == 48, place);
    };

    model.selection.choose(lead, clip, false);
    model.publish();
    require(!host.roll.typing_keyboard && !host.keys_button.getToggleState(), "Instrument mode was on at the start");
    require(send(host.arrangement, letter('i')) && host.properties_popup && heard.empty(), "I did not open the inspector with the mode off");
    host.close_properties();
    require(send(host.arrangement, juce::KeyPress('k', juce::ModifierKeys::ctrlModifier, 0)) && host.roll.typing_keyboard &&
            host.keys_button.getToggleState(), "Ctrl+K did not turn the instrument mode on");
    require(host.keys_button.getTooltip().contains("Playing Lead from C3"), "The lamp does not name the track and the octave");
    model.selection.notes = {find_source(*model.view.project, locate(*model.view.project, clip).source->id)->notes.front().id};
    model.selection.piano = true;
    plays_everywhere(host.roll, "The Piano Roll");
    plays_everywhere(host.arrangement, "The arrangement");
    plays_everywhere(host.play_button, "The transport");
    host.dispatch(piano_view);
    require(!host.roll.isVisible(), "The Piano Roll did not close");
    plays_everywhere(host.arrangement, "The arrangement without the Piano Roll");
    host.show_instrument(lead);
    auto* knob = first_child<DeviceKnob>(host.instrument_editor);
    require(knob, "The instrument panel has no knob");
    plays_everywhere(*knob, "The instrument panel");
    require(image(host, run.getChildFile("instrument-mode.png"), 2.0f), "Cannot capture the instrument mode");
    host.setSize(900, 600);
    require(host.keys_button.getWidth() >= 60 && !host.keys_button.getBounds().intersects(host.click_button.getBounds()),
            "The transport has no room for the lamp in a narrow window");
    require(image(host, run.getChildFile("instrument-mode-narrow.png"), 1.0f), "Cannot capture the narrow transport");
    host.setSize(1280, 800);
    host.close_instrument();
    host.show_fx(lead.value);
    plays_everywhere(host.fx_chain, "The FX chain");
    host.close_chain();
    host.dispatch(mixer_view);
    require(host.keys_button.isVisible(), "The mixer hides the lamp");
    plays_everywhere(host.mixer, "The mixer");
    host.dispatch(mixer_view);

    // Shortcuts that are not on note keys keep working.
    require(send(host.arrangement, juce::KeyPress('b', juce::ModifierKeys::ctrlModifier, 0)) && host.show_patterns && heard.empty(),
            "Ctrl shortcuts stopped working");
    host.dispatch(pattern_library);

    // A field for text writes, and ends what is held.
    heard.clear();
    ended.clear();
    require(send(host.arrangement, letter('z')) && heard.size() == 1, "Z did not play");
    host.name_track({}, 0);
    host.track_name.selectAll();
    require(send(host.track_name, letter('z')) && send(host.track_name, letter('s')), "The text field refused a letter");
    require(host.track_name.getText() == "zs" && heard.size() == 1, "A name was played instead of written");
    require(ended == heard, "A text field left a note hanging");
    host.track_name.onEscapeKey();
    require(send(host.arrangement, letter('z')) && heard.size() == 2, "The mode did not resume after the text field");

    // The next track ends the held note and takes the keyboard.
    model.selection.choose(bass, {}, false);
    model.publish();
    require(ended == heard && host.keys_button.getTooltip().contains("Playing Bass"), "Another track left a note hanging");
    host.key_watch.follow(nullptr);
    require(send(host.arrangement, letter('z')) && heard.size() == 3, "The new track does not play");
    host.key_watch.follow(nullptr);
    require(ended == heard, "Leaving the window left a note hanging");

    host.roll.live_key = real_key;
    model.selection.choose(voice, {}, false);
    model.publish();
    const auto silent = layout();
    require(send(host.arrangement, letter('s')) && host.message == "Voice has no instrument to play" && layout() == silent,
            "A track without an instrument gave no message or a shortcut");
    host.roll.release_key('s');
    require(send(host.arrangement, juce::KeyPress('k', juce::ModifierKeys::ctrlModifier, 0)) && !host.roll.typing_keyboard &&
            send(host.arrangement, letter('a')) && host.arrangement.automation, "Ctrl+K did not turn the instrument mode off");
    host.dispatch(automation_view);

    // The narrowest window keeps the lamp clear of its neighbours.
    for (const int width : {850, 999, 1000, 1050, 1280, 1920}) {
        host.setSize(width, 600);
        require(host.keys_button.getWidth() >= KeysLamp::least_width && host.keys_button.getX() >= host.playback_target.getRight() &&
                host.keys_button.getRight() <= host.effective_tempo.getX() && host.snap.getRight() <= host.audio_button.getX() &&
                host.audio_button.getWidth() >= 60 && host.elapsed.isVisible() == (width >= 1000),
                "The lamp does not fit the transport");
    }
}

// Audio choices wait for Apply, and a device that fails leaves the previous one in use.
void Workspace::verify_audio_settings(const juce::File& run) {
    juce::PropertiesFile prefs(run.getChildFile("audio.settings"), juce::PropertiesFile::Options{});
    const auto host = std::make_unique<Workspace>(state.devices, &prefs, true);
    host->setSize(1280, 800);
    auto& manager = host->transport.manager;
    manager.addAudioDeviceType(std::make_unique<FakeSystem>("System A", juce::StringArray{"Speakers", "Interface", "Broken"}));
    manager.addAudioDeviceType(std::make_unique<FakeSystem>("System B", juce::StringArray{"Speakers"}));
    const auto device = [&] { auto* now = manager.getCurrentAudioDevice(); return now ? now->getTypeName() + "/" + now->getName() : juce::String(); };
    host->dispatch(devices);
    require(host->settings_panel && host->settings_panel->current().getName() == "Audio", "Audio Settings did not open its section");
    auto& page = dynamic_cast<AudioSettings&>(host->settings_panel->current());
    const auto pick = [&](const char* name, const char* value) {
        auto* box = control<juce::ComboBox>(page, name);
        require(box && box->isEnabled(), "An audio choice is missing or disabled");
        for (int i = 0; i < box->getNumItems(); ++i)
            if (box->getItemText(i) == value) return box->setSelectedItemIndex(i, juce::sendNotificationSync);
        throw std::runtime_error("An audio value is missing");
    };
    const auto shown = [&](const char* name) { return control<juce::ComboBox>(page, name)->getText(); };
    const auto press = [&](const char* name) {
        auto* button = control<juce::Button>(*host->settings_panel, name);
        require(button && button->isEnabled(), "An audio button is missing or disabled");
        button->onClick();
    };
    require(device() == "System A/Speakers" && shown("Output device") == "Speakers" && !page.waiting(), "The default device is not shown");
    pick("Sample rate", "96000");
    pick("Buffer size", "512");
    pick("Output channels", "Phones L + Phones R");
    require(page.waiting() && manager.getCurrentAudioDevice()->getCurrentSampleRate() != 96'000, "A choice did not wait for Apply");
    require(image(*host->settings_panel, run.getChildFile("settings-audio.png"), 2.0f), "Cannot capture Audio");
    press("Apply");
    const auto setup = manager.getAudioDeviceSetup();
    require(!page.waiting() && setup.sampleRate == 96'000 && setup.bufferSize == 512 && setup.outputChannels.toString(2) == "1100" &&
                shown("Output channels") == "Phones L + Phones R", "Apply did not use the choices");
    pick("Output device", "Interface");
    require(device() == "System A/Speakers", "A new device did not wait for Apply");
    press("Revert");
    require(shown("Output device") == "Speakers" && shown("Sample rate") == "96000" && !page.waiting(), "Revert kept a choice");
    pick("Output device", "Broken");
    press("Apply");
    require(device() == "System A/Speakers" && manager.getAudioDeviceSetup().sampleRate == 96'000 && page.summary().contains("previous device"),
            "A failed device did not leave the previous one");
    require(image(*host->settings_panel, run.getChildFile("settings-audio-failed.png"), 2.0f), "Cannot capture the failure");
    require(prefs.getValue("audioDevice").contains("Speakers"), "The working device was not remembered");
    pick("Output channels", "Left (mono)");
    press("Apply");
    pick("Output channels", "Default channels");
    press("Apply");
    require(manager.getAudioDeviceSetup().outputChannels.toString(2) == "11", "Default channels stayed mono");
    pick("Audio system", "System B");
    require(device() == "System A/Speakers" && shown("Output device") == "Speakers", "A new system did not wait for Apply");
    press("Apply");
    require(device() == "System B/Speakers" && prefs.getValue("audioDevice").contains("System B"), "The new system was not used");
    host->dispatch(dark_theme);
    press("Restore Defaults");
    require(device() == "System B/Speakers" && page.waiting(), "The defaults did not wait for Apply");
    press("Apply");
    require(device() == "System A/Speakers" && !prefs.containsKey("audioDevice") && !host->dark, "The default device was not restored");
}

bool Workspace::verify(const juce::File& folder) {
    try {
        const auto run = folder.getChildFile("run-" + juce::Uuid().toString());
        require(run.createDirectory().wasOk(), "Cannot create verification directory");
        setSize(1280, 800);
        require(dark && !rack_window.isVisible() && !patterns.isVisible(), "Unexpected startup workspace");
        {
            // Drive the real transport without a driver. The stamp is shared by
            // the typing producer and the callback, independent of runner load.
            auto studio = std::make_unique<Workspace>(state.devices, nullptr, true);
            studio->setSize(1280, 800);
            auto& engine = studio->transport;
            engine.verify_device(48000, 480);
            auto& model = studio->state;
            const TrackId destination{model.commit({AddTrack{"Take"}}).front()};
            model.selection.track = destination;
            const auto prior = model.view.revision;
            engine.count_in = true;
            engine.verify_stamp = 1000000;
            studio->dispatch(typing_keys);
            studio->dispatch(record_midi);
            for (int attempt = 0; attempt < 4000 && !engine.running(); ++attempt) {
                studio->timerCallback();
                juce::Thread::sleep(1);
            }
            require(engine.running() && engine.counting(), "MIDI count-in unavailable on an empty track");
            std::array<float, 480> left{}, right{};
            const auto advance = [&](int blocks) {
                for (int i = 0; i < blocks; ++i) {
                    engine.verify_stamp += 10000;
                    engine.verify_callback(left, right);
                }
            };
            for (int i = 0; i < 2000 && engine.counting(); ++i) advance(1);
            require(!engine.counting() && engine.position().value == 0, "Count-in moved the playhead");
            advance(10);
            require(studio->roll.typing_key(juce::KeyPress('Z')), "Typing on an empty track failed");
            advance(50);
            require(model.view.revision == prior && !engine.midi_pass()->capture.events().empty(), "Held note was lost or committed early");
            studio->roll.release_key('Z');
            studio->dispatch(record_midi);
            advance(1);
            studio->timerCallback();
            require(model.view.revision == prior + 1 && model.view.project->sources.size() == 1, "MIDI take did not commit once");
            const auto& keys = model.view.project->sources.front().notes;
            const TempoIndex clock(model.view.project->tempos, 48000);
            require(keys.size() == 1 && std::abs(keys.front().data.duration.value -
                    (clock.tick({28800}).value - clock.tick({4800}).value)) <= 1, "Typing release missed the held length");
            model.selection.choose(destination, model.view.project->tracks.front().clips.front().id, false);
            model.publish();
            studio->show_piano = true;
            studio->resized();
            studio->roll.set_recording(true);
            studio->roll.step_cursor = 0;
            studio->roll.snap = 120;
            for (const int code : {'Z', 'X', 'C', 'V'}) {
                studio->roll.chord_start -= 100.0;
                require(studio->roll.press_key(code), "Overlapping step key failed");
            }
            require(studio->roll.step_cursor == 360, "Legato steps collapsed into one chord");
            studio->roll.set_recording(false);
            engine.verify_device_stop();
        }
        {
            juce::PropertiesFile prefs(run.getChildFile("legacy.settings"), juce::PropertiesFile::Options{});
            prefs.setValue("dark", false);
            prefs.setValue("rackVisible", true);
            prefs.setValue("browser", 1);
            auto startup = std::make_unique<Workspace>(state.devices, &prefs, true);
            startup->setSize(1280, 800);
            require(startup->dark && !startup->rack_window.isVisible() && !startup->patterns.isVisible(),
                    "Legacy workspace settings reopened the pattern editors");
            startup->dispatch(dark_theme);
            startup->dispatch(pattern_library);
            startup->show_channel_rack();
            startup.reset();
            startup = std::make_unique<Workspace>(state.devices, &prefs, true);
            startup->setSize(1280, 800);
            require(!startup->dark && !startup->rack_window.isVisible() && !startup->patterns.isVisible(),
                    "An explicit light theme or closed startup panes were lost");
        }
        verify_project_files(run);
        verify_settings(run);
        verify_agent_settings(run);
        verify_instrument_mode(run);
        verify_audio_settings(run);
        dispatch(pattern_library);
        show_channel_rack();
        require(rack_window.isVisible() && patterns.isVisible(), "Cannot open pattern tools");
        scripted_replace = scripted_replace.value_or(1);
        dispatch(new_project);
        require(!rack_window.isVisible() && !patterns.isVisible(), "Pattern tools survived project replacement");
        arrangement.mouseDown(mouse(arrangement, {18, ruler_height + 12}, 2));
        require(track_name.isVisible(), "Double-click missed track naming");
        track_name.setText("Band", false);
        track_name.onReturnKey();
        const auto band = state.selection.track;
        dispatch(add_child);
        track_name.setText("Guitar", false);
        track_name.onReturnKey();
        require(state.view.project->tracks.size() == 2 && state.view.project->tracks.back().parent == band,
                "Subtrack was not linked");
        const auto guitar = state.selection.track;
        dispatch(add_track);
        const auto layer = state.selection.track;
        const auto drag_header = [&](int from, int to) {
            const juce::Point<int> start{56, ruler_height + from * arrangement.lane_height + 12};
            const juce::Point<int> finish{56, ruler_height + to * arrangement.lane_height + 12};
            arrangement.mouseDown(mouse(arrangement, start));
            arrangement.mouseDrag(mouse(arrangement, finish, 1, start, true));
            arrangement.mouseUp(mouse(arrangement, finish));
        };
        drag_header(2, 1);
        require(state.view.project->tracks.back().parent == guitar, "Nested header drop failed");
        require(image(*this, run.getChildFile("nested.png"), 1), "Nested capture failed");
        const auto before_cycle = state.view.revision;
        drag_header(0, 2);
        require(state.view.revision == before_cycle, "Cyclic header drop changed the project");
        drag_header(1, 3);
        require(!state.view.project->tracks[1].parent.value && state.view.project->tracks[2].id == layer &&
                state.view.project->tracks[2].parent == guitar, "Unnest split the subtree");
        dispatch(undo);
        dispatch(undo);
        dispatch(undo);
        auto* mute_track = control<juce::TextButton>(arrangement, "Mute Guitar");
        require(mute_track, "Missing arrangement mute");
        mute_track->onClick();
        require(state.view.project->tracks.back().mix.mute, "Mute changed the wrong track");
        dispatch(undo);
        dispatch(undo);
        dispatch(undo);
        require(!state.dirty(), "Track creation did not undo cleanly");
        scripted_replace = scripted_replace.value_or(1);
        dispatch(new_project);
        Session mirror(Project{"Untitled", 120'000, 1, {}}, state.devices);
        const auto api = [&](const std::string& line) {
            std::istringstream input("KJ-EDIT 1\n" + line + "\n");
            const auto result = mirror.commit(mirror.snapshot().revision, read_batch(input));
            require(*result.state.project == *state.view.project, ("GUI/API mismatch: " + line).c_str());
        };
        dispatch(add_track);
        api("tracks.add \"Track 1\"\ndevices.remove-instrument 1");
        const juce::Point<int> lane{header_width + 4, ruler_height + 12};
        arrangement.mouseDown(mouse(arrangement, lane, 2));
        require(state.view.project->tracks.front().clips.size() == 1, "Arrangement create failed");
        api("clips.add 1 \"MIDI Clip\" 0 3840");
        arrangement.mouseDown(mouse(arrangement, lane, 2));

        require(inspector.getParentComponent() == nullptr && arrangement.getWidth() == getWidth(),
                "Inspector reserved space without being requested");
        dispatch(inspector_view);
        require(properties_popup && properties_popup->isVisible() && arrangement.getWidth() == getWidth(),
                "Context inspector changed arrangement width");
        close_properties();
        require(inspector.getParentComponent() == nullptr, "Inspector remained attached after dismissal");

        std::optional<unsigned> preview_pitch;
        roll.audition = [&](unsigned pitch, unsigned) { preview_pitch = pitch; };
        const auto before_audition = state.view.revision;
        const juce::Point<int> key{keyboard_width / 2, ruler_height + 8};
        roll.mouseDown(mouse(roll, key));
        roll.mouseUp(mouse(roll, key));
        require(preview_pitch.has_value() && *preview_pitch >= 60 && state.view.revision == before_audition,
                "Piano key did not audition in a useful register without editing");

        const juce::Point<int> outside{keyboard_width + static_cast<int>(roll.timeline.x(bar)) + 8, key.y};
        roll.mouseDown(mouse(roll, outside));
        roll.mouseUp(mouse(roll, outside));
        require(state.view.revision == before_audition, "Click beyond the clip unexpectedly inserted a note");

        preview_pitch.reset();
        const juce::Point<int> note{keyboard_width + 21, key.y};
        roll.mouseDown(mouse(roll, note));
        roll.mouseUp(mouse(roll, note));
        require(state.view.project->sources.front().notes.size() == 1, "Note create failed");
        const auto created = state.view.project->sources.front().notes.front();
        require(preview_pitch == created.data.pitch && state.view.revision == before_audition + 1,
                "A single click did not commit and audition the inserted note");
        const auto pitch = std::to_string(created.data.pitch);
        const auto moved_pitch = std::to_string(created.data.pitch - 1);
        api("midi.add-note 2 240 480 " + pitch + " 96");
        const auto handle = juce::Point<int>{keyboard_width + static_cast<int>(roll.timeline.x(created.data.start.value)) + 6,
                                            ruler_height + 8};
        const auto released = handle.translated(47, 15);
        const auto base = state.view.revision;
        roll.mouseDown(mouse(roll, handle));
        roll.mouseDrag(mouse(roll, released, 1, handle, true));
        require(state.view.revision == base, "Gesture preview advanced revision");
        roll.cancel();
        roll.mouseUp(mouse(roll, released, 1, handle, true));
        require(state.view.revision == base, "Cancelled note gesture advanced revision");
        roll.mouseDown(mouse(roll, handle));
        roll.mouseDrag(mouse(roll, released, 1, handle, true));
        roll.mouseUp(mouse(roll, released, 1, handle, true));
        require(state.view.revision == base + 1, "Gesture was not a single commit");

        api("midi.move-notes 2 480 -1 3");
        auto changed = state.view.project->sources.front().notes.front();
        require(changed.id == created.id && changed.data.pitch + 1 == created.data.pitch &&
                changed.data.start.value > created.data.start.value, "Moved note identity or position is incorrect");
        const auto edge = juce::Point<int>{
            keyboard_width + static_cast<int>(roll.timeline.x(changed.data.start.value + changed.data.duration.value)) - 2,
            released.y - 3};
        roll.mouseDown(mouse(roll, edge));
        roll.mouseDrag(mouse(roll, edge.translated(47, 0), 1, edge, true));
        roll.mouseUp(mouse(roll, edge.translated(47, 0), 1, edge, true));
        api("midi.edit-note 3 720 960 " + moved_pitch + " 96");
        auto resized = state.view.project->sources.front().notes.front();
        require(resized.data.duration.value > changed.data.duration.value, "Note resize failed");
        const int velocity_y = roll.getHeight() - 5 - static_cast<int>(resized.data.velocity) *
                               (velocity_height - 12) / 127;
        const juce::Point<int> velocity_point{keyboard_width + static_cast<int>(roll.timeline.x(resized.data.start.value)) + 1,
                                             velocity_y + 1};
        roll.mouseDown(mouse(roll, velocity_point));
        roll.mouseDrag(mouse(roll, velocity_point.translated(0, 12), 1, velocity_point, true));
        roll.mouseUp(mouse(roll, velocity_point.translated(0, 12), 1, velocity_point, true));
        api("midi.edit-note 3 720 960 " + moved_pitch + " 70");
        auto edited = state.view.project->sources.front().notes.front();
        require(edited.data.velocity < resized.data.velocity, "Velocity drag failed");

        dispatch(duplicate);
        api("midi.duplicate-notes 2 3");
        require(state.view.project->sources.front().notes.size() == 2, "Duplicate note failed");
        dispatch(undo);
        const auto undone = mirror.undo(mirror.snapshot().revision);
        require(*undone.project == *state.view.project, "API/GUI undo mismatch");
        dispatch(redo);
        const auto redone = mirror.redo(mirror.snapshot().revision);
        require(*redone.project == *state.view.project, "API/GUI redo mismatch");

        dispatch(select_all);
        dispatch(copy_notes);
        transport.seek({0});
        dispatch(paste_notes);
        api("midi.add-note 2 0 960 " + moved_pitch + " 70\nmidi.add-note 2 960 960 " + moved_pitch + " 70");
        dispatch(delete_selection);
        api("midi.remove-note 5\nmidi.remove-note 6");
        const auto insert = juce::Point<int>{keyboard_width + 71, ruler_height + 33};
        roll.snap = 0;
        roll.mouseDown(mouse(roll, insert));
        roll.mouseUp(mouse(roll, insert));
        const auto third = state.view.project->sources.front().notes.back();
        require(third.id.value == 7 && third.data.start.value % 240 != 0, "Off-grid insertion failed");
        api("midi.add-note 2 " + std::to_string(third.data.start.value) + " 480 " +
            std::to_string(third.data.pitch) + " 70");
        roll.snap = 240;
        dispatch(quantize_notes);
        api("midi.quantize-notes 2 240 7");
        snap.setSelectedId(6, juce::sendNotificationSync);
        require(roll.snap == 160 && arrangement.snap == 160, "Triplet snap did not reach both editors");
        snap.setSelectedId(1, juce::sendNotificationSync);
        const auto quantized = state.view.revision;
        dispatch(quantize_notes);
        require(state.view.revision == quantized, "Quantize no-op created a revision");
        const auto clip_id = state.selection.clip;
        dispatch(add_track);
        api("tracks.add \"Track 2\"\ndevices.remove-instrument " + std::to_string(state.selection.track.value));
        const auto moved = juce::Point<int>{header_width + 56, ruler_height + arrangement.lane_height + 12};
        arrangement.mouseDown(mouse(arrangement, lane));
        const auto move_base = state.view.revision;
        arrangement.mouseDrag(mouse(arrangement, moved, 1, lane, true));
        arrangement.mouseUp(mouse(arrangement, moved, 1, lane, true));
        require(state.view.revision == move_base + 1, "Arrangement drag did not commit once");
        api("clips.move 2 8 960");
        const auto relocated = locate(*state.view.project, clip_id);
        require(relocated.track && relocated.track->id == state.view.project->tracks.back().id &&
                relocated.clip->start.value > 0, "Cross-track clip move failed");

        const auto arr_edge = juce::Point<int>{header_width + static_cast<int>(arrangement.timeline.x(
            relocated.clip->start.value + relocated.clip->length.value)) - 3, moved.y};
        const auto original_length = relocated.clip->length;
        arrangement.mouseDown(mouse(arrangement, arr_edge));
        arrangement.mouseDrag(mouse(arrangement, arr_edge.translated(56, 0), 1, arr_edge, true));
        arrangement.mouseUp(mouse(arrangement, arr_edge.translated(56, 0), 1, arr_edge, true));
        require(locate(*state.view.project, clip_id).clip->length > original_length, "Arrangement resize failed");
        api("clips.resize 2 4800");
        dispatch(duplicate);
        api("clips.duplicate 2 8 5760");
        dispatch(undo);
        require(*mirror.undo(mirror.snapshot().revision).project == *state.view.project, "Clip duplicate undo mismatch");

        effective_tempo.showEditor();
        effective_tempo.getCurrentTextEditor()->setText("132.5", false);
        effective_tempo.hideEditor(false);
        require(state.view.project->initial_tempo() == 132'500, "Tempo entry failed");
        api("project.set-tempo 132500");

        require(image(*this, run.getChildFile("edited-arrangement.png"), 1), "Edited arrangement screenshot failed");

        state.selection.choose(locate(*state.view.project, clip_id).track->id, clip_id, false);
        state.selection.piano = true;
        state.publish();
        const auto selected_box = roll.note_box(edited.data);
        const juce::Point<int> selected{keyboard_width + static_cast<int>(selected_box.getX()) + 6,
                                       static_cast<int>(selected_box.getCentreY())};
        const auto chord_point = selected.translated(0, roll.pitch_height * 2);
        roll.mouseDown(mouse(roll, chord_point));
        roll.mouseUp(mouse(roll, chord_point));
        const auto chord = locate(*state.view.project, clip_id).source->notes.back();
        require(chord.data.start.value == 720 && chord.data.pitch != edited.data.pitch, "Chord insertion failed");
        api("midi.add-note 2 720 480 " + std::to_string(chord.data.pitch) + " 70");
        roll.mouseDown(mouse(roll, selected, 1, {}, false, juce::ModifierKeys::shiftModifier));
        require(state.selection.notes == std::set<NoteId>{created.id, chord.id}, "Shift selection lost a chord member");
        require(image(*this, run.getChildFile("chord-selection.png"), 1), "Chord screenshot failed");
        const auto group_base = state.view.revision;
        const auto destination = selected.translated(24, 0);
        roll.mouseDown(mouse(roll, selected));
        roll.mouseDrag(mouse(roll, destination, 1, selected, true));
        roll.mouseUp(mouse(roll, destination, 1, selected, true));
        require(state.view.revision == group_base + 1, "Chord drag was not one transaction");
        api("midi.move-notes 2 240 0 3," + std::to_string(chord.id.value));
        auto overlapping = chord.data;
        overlapping.start.value += 240;
        const auto overlapping_pitch = std::to_string(chord.data.pitch);
        const Command overlap = AddNote{clip_id, overlapping};
        const auto overlap_id = NoteId{state.commit({overlap}).front()};
        api("midi.add-note 2 960 480 " + overlapping_pitch + " 70");
        const auto overlap_point = chord_point.translated(24, 0);
        roll.mouseDown(mouse(roll, overlap_point, 1, {}, false, juce::ModifierKeys::altModifier));
        const auto first_hit = state.selection.notes;
        roll.mouseDown(mouse(roll, overlap_point, 1, {}, false, juce::ModifierKeys::altModifier));
        require(first_hit.size() == 1 && state.selection.notes.size() == 1 &&
                first_hit != state.selection.notes &&
                (first_hit.contains(overlap_id) || state.selection.notes.contains(overlap_id)),
                "Alt-click did not cycle overlapping notes");
        require(roll.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)) &&
                state.selection.notes.empty(), "Escape did not clear the selection");
        const auto boundary = juce::Point<int>{
            keyboard_width + static_cast<int>(roll.timeline.x(4799)), selected.y + roll.pitch_height * 4};
        roll.mouseDown(mouse(roll, boundary));
        roll.mouseUp(mouse(roll, boundary));
        const auto last_note = locate(*state.view.project, clip_id).source->notes.back();
        require(last_note.data.start.value == 4560 && last_note.data.duration.value == 240,
                "Insertion at the clip boundary did not clamp duration");
        api("midi.add-note 2 4560 240 " + std::to_string(last_note.data.pitch) + " 70");
        const auto start_box = roll.note_box(overlapping);
        const juce::Point<int> stale_start{keyboard_width + static_cast<int>(start_box.getX()) + 6,
                                          static_cast<int>(start_box.getCentreY())};
        const auto stale_end = stale_start.translated(48, 0);
        roll.mouseDown(mouse(roll, stale_start));
        roll.mouseDrag(mouse(roll, stale_end, 1, stale_start, true));
        state.commit({SetTempo{134'000}});
        api("project.set-tempo 134000");
        const auto stale = state.view;
        roll.mouseUp(mouse(roll, stale_end, 1, stale_start, true));
        require(state.view.project == stale.project && state.view.revision == stale.revision,
                "A stale drag overwrote the new revision");
        {
            // The computer keyboard plays the piano roll in the FL Studio layout and records step input.
            // It runs after the scripted API mirror steps that name entity ids, since recording allocates new ones.
            std::vector<unsigned> heard;
            auto previous_live_key = std::move(roll.live_key);
            std::vector<unsigned> ended;
            roll.live_key = [&](unsigned value, unsigned strength) { (strength ? heard : ended).push_back(value); };
            const auto typed_base = state.view.revision;
            require(!roll.typing_keyboard && !roll.keyPressed(juce::KeyPress('z')) && heard.empty(), "Instrument mode was not off at first");
            dispatch(typing_keys);
            require(roll.typing_keyboard && roll.keyPressed(juce::KeyPress('z')) && heard == std::vector<unsigned>{48} &&
                    state.view.revision == typed_base, "Typing Z did not play C3 without editing");
            require(roll.press_key('Z') && heard.size() == 1, "Keyboard auto-repeat replayed a held key");
            roll.release_key('Z');
            require(roll.keyPressed(juce::KeyPress('q')) && heard.back() == 60, "Typing Q did not play C4");
            roll.release_key('Q');
            require(ended == heard, "Typing releases did not reach the live instrument");
            require(!roll.keyPressed(juce::KeyPress('z', juce::ModifierKeys::ctrlModifier, 0)) && heard.size() == 2,
                    "Ctrl shortcuts were captured as notes");
            require(roll.press_key('Z') && roll.press_key('C'), "Typing chord unavailable");
            key_watch.follow(nullptr);
            require(ended.size() == heard.size(), "Focus loss left typing keys held");
            require(roll.press_key('Z'), "Typing did not resume after focus loss");
            require(roll.keyPressed(juce::KeyPress(juce::KeyPress::pageUpKey)) && roll.keyboard_base == 60,
                    "Page Up did not raise the typing keyboard octave");
            require(ended.size() == heard.size(), "Octave change left a key held");
            require(roll.keyPressed(juce::KeyPress(juce::KeyPress::pageDownKey)) && roll.keyboard_base == 48,
                    "Page Down did not lower the typing keyboard octave");
            dispatch(record_keys);
            require(roll.recording, "Record Keys did not arm step input");
            const auto source_id = state.selection.editing(*state.view.project).source->id;
            const auto before_step = find_source(*state.view.project, source_id)->notes.size();
            roll.step_cursor = 1920;
            roll.press_key('Z');
            roll.press_key('C');
            roll.release_key('Z');
            require(roll.step_cursor == 1920, "Step input advanced before the chord was released");
            roll.release_key('C');
            require(roll.step_cursor == 1920 + roll.snap, "Step input did not advance by the snap step");
            const auto& stepped = find_source(*state.view.project, source_id)->notes;
            require(stepped.size() == before_step + 2, "Step input did not record the chord");
            std::string recorded;
            for (std::size_t index = before_step; index < stepped.size(); ++index) {
                const auto& n = stepped[index].data;
                require(n.start.value == 1920 && n.duration.value == roll.snap &&
                        n.pitch == (index == before_step ? 48u : 52u), "Step input recorded the wrong chord");
                recorded += (recorded.empty() ? "" : "\n") + std::string("midi.add-note 2 1920 ") +
                            std::to_string(n.duration.value) + " " + std::to_string(n.pitch) + " " + std::to_string(n.velocity);
            }
            api(recorded);
            dispatch(record_keys);
            dispatch(typing_keys);
            roll.live_key = std::move(previous_live_key);
            require(!roll.recording, "Record Keys did not disarm");
            roll.audition = [&](unsigned value, unsigned) { preview_pitch = value; };
        }

        const auto target = run.getChildFile("desktop-roundtrip.kj");
        auto before = *state.view.project;
        const auto output_name = target.getFullPathName().toStdString();
        save_project_to(std::filesystem::path(std::u8string(output_name.begin(), output_name.end())));
        require(target.existsAsFile() && !state.dirty(), "Save failed or remained dirty");
        scripted_replace = 0;
        dispatch(new_project);
        require(!state.view.project->tracks.empty(), "New Project replaced a saved project without confirmation");
        scripted_replace = 1;
        dispatch(new_project);
        require(state.view.project->tracks.empty(), "Project reset failed");
        require(load(target), "Saved project could not reopen");
        require(*state.view.project == before, "Save/reopen changed project data");
        const auto output = run.getChildFile("desktop-export.wav");
        export_to(output);
        if (export_job.joinable()) export_job.join();
        require(output.existsAsFile() && output.getSize() > 44, "WAV export failed");

        Project stress{"Stress", 120'000, 1, {}};
        for (int i = 0; i < 32; ++i) {
            Track track{{stress.next_id++}, "MIDI " + std::to_string(i + 1), {}};
            for (int c = 0; c < 16; ++c) {
                const SourceId id{stress.next_source_id++};
                MidiClip clip{{stress.next_id++}, "Phrase", {c * bar}, {bar}, id};
                MidiSource source{id, "Phrase", {bar}, {}};
                for (int n = 0; n < 16; ++n) {
                    source.notes.push_back({{stress.next_id++}, {{n * 240}, {180}, static_cast<unsigned>(48 + n), 84}});
                }
                track.clips.push_back(std::move(clip));
                stress.sources.push_back(std::move(source));
            }
            stress.tracks.push_back(std::move(track));
        }
        state.replace(std::move(stress));
        state.selection.choose(state.view.project->tracks.front().id, state.view.project->tracks.front().clips.front().id, false);
        state.publish();
        require(image(*this, run.getChildFile("large-project.png"), 1), "Stress project could not paint");

        state.replace(Project{"Pattern Parity", 120'000, 1, {}});
        dispatch(add_track);
        // Desktop tracks start audio-only (UX-003); give this one the default instrument that tracks.add assigns,
        // so the GUI file matches the MCP composition byte for byte.
        state.commit({AssignInstrument{state.selection.track, std::string(state.devices.default_type())}});
        require(keyPressed(juce::KeyPress('B', juce::ModifierKeys::ctrlModifier, 0)) && patterns.isVisible(),
                "Pattern library keyboard shortcut did not open the panel");
        patterns.create.onClick();
        require(state.selection.source == SourceId{1} && state.view.project->sources.front().length.value == 4 * bar,
                "Pattern library did not create an unplaced four-bar source");
        patterns.properties.onClick();
        juce::TextEditor* name_edit = nullptr;
        for (auto* child : inspector.getChildren())
            if (auto* edit = dynamic_cast<juce::TextEditor*>(child); edit && edit->getText() == "MIDI Pattern")
                name_edit = edit;
        require(name_edit != nullptr, "Pattern properties did not display the name");
        name_edit->setText("Beacon", false);
        name_edit->onReturnKey();
        close_properties();
        roll.last_duration = 480;
        roll.velocity = 96;
        roll.snap = 240;
        const juce::Point<int> source_grid{keyboard_width + 1, roll.y(69) + 3};
        roll.mouseDown(mouse(roll, source_grid));
        roll.mouseUp(mouse(roll, source_grid));
        require(state.view.project->sources.front().notes.size() == 1, "Unplaced source note was not created");
        require(state.view.project->sources.front().notes.front().data == NoteData{{0}, {480}, 69, 96},
                "Pattern note did not match the test gesture");
        patterns.place.onClick();
        require(state.selection.clip == ClipId{3}, "Pattern placement did not select the new clip");
        dispatch(duplicate_linked);
        const auto choose = [&](ClipId id, bool piano) {
            state.selection.choose({1}, id, false);
            state.selection.piano = piano;
            state.publish();
        };
        choose({4}, false);
        dispatch(duplicate_linked);
        choose({4}, true);
        dispatch(select_all);
        require(nudge(juce::KeyPress(juce::KeyPress::rightKey)), "Piano roll did not nudge the linked note");
        require(state.uses({1}) == 3 && context.getText().contains("Shared by 3 placements") &&
                locate(*state.view.project, {3}).source->notes.front().data.start.value == 240,
                "Linked edit did not reach the other placements");
        choose({5}, true);
        dispatch(make_unique);
        require(locate(*state.view.project, {5}).source->id == SourceId{2}, "Make Unique did not rebind the placement");
        dispatch(undo);
        require(locate(*state.view.project, {5}).source->id == SourceId{1}, "Undo did not restore the linked source");
        dispatch(redo);
        dispatch(select_all);
        require(nudge(juce::KeyPress(juce::KeyPress::upKey)), "Piano roll did not transpose the detached note");
        choose({5}, false);
        dispatch(duplicate);
        require(state.view.project->sources.size() == 3 &&
                locate(*state.view.project, {7}).source->notes.front().data.pitch == 70 &&
                locate(*state.view.project, {3}).source->notes.front().data.pitch == 69,
                "Independent duplication or variation changed the shared source");
        arrangement.timeline.zoom(0.10, 0);
        choose({4}, true);
        patterns.show({1});
        dark = false;
        change_theme();
        require(image(*this, run.getChildFile("patterns-light.png"), 1), "Pattern light capture failed");
        dark = true;
        change_theme();
        setSize(850, 600);
        require(patterns.getWidth() > 200 && roll.getWidth() > 550 && !patterns.getBounds().intersects(roll.getBounds()),
                "Pattern panel obscured the piano roll at minimum window size");
        require(image(*this, run.getChildFile("patterns-dark-200pct.png"), 2), "Pattern dark capture failed");
        const auto pattern_saved = run.getChildFile("pattern-gui.kj");
        const auto pattern_snapshot = state.view.project;
        state.save(pattern_saved.getFullPathName().toWideCharPointer());
        scripted_replace = scripted_replace.value_or(1);
        dispatch(new_project);
        require(load(pattern_saved) && *state.view.project == *pattern_snapshot, "Pattern project changed on reopen");
        require(state.history_available(false), "Undo did not survive reopening the saved project");
        dispatch(undo);
        require(*state.view.project != *pattern_snapshot && state.dirty(), "Undo after reopening did not restore an earlier state");
        dispatch(redo);
        require(*state.view.project == *pattern_snapshot, "Redo after reopening did not return to the saved state");
        {
            // Arrangement clipboard: copy pastes an independent clip at the snapped playhead on the selected
            // track, cut removes and the next paste restores the same pattern data. Alt+S toggles snapping.
            state.selection.piano = false;
            state.commit({AddTrack{"Copy source"}, AddTrack{"Copy target"}});
            const auto& tracks = state.view.project->tracks;
            const auto source_track = tracks[tracks.size() - 2].id, target_track = tracks.back().id;
            const auto made = state.commit({AddClip{source_track, "Riff", {ticks_per_quarter * 3}, {ticks_per_quarter * 4}}});
            const ClipId riff{made.front()};
            const auto riff_source = locate(*state.view.project, riff).clip->source;
            state.selection.clips = {riff};
            state.selection.regions.clear();
            state.selection.track = target_track;
            dispatch(paste_notes);
            require(state.view.project->tracks.back().clips.empty(), "Paste without a copy changed the project");
            dispatch(copy_notes);
            require(items.clips.size() == 1 && items.clips[0].offset == 0 && items.clips[0].row == 0, "Copy missed the clip");
            const auto playhead = arrangement.snapped(transport.position().value);
            dispatch(paste_notes);
            const auto& pasted = state.view.project->tracks.back().clips;
            require(pasted.size() == 1 && pasted[0].start.value == playhead && pasted[0].source != riff_source &&
                    pasted[0].length.value == ticks_per_quarter * 4, "Paste did not place an independent copy at the playhead");
            require(state.selection.clips == std::set<ClipId>{pasted[0].id}, "Paste did not select the pasted clip");
            state.selection.clips = {riff};
            dispatch(cut_items);
            require(!locate(*state.view.project, riff).clip && state.selection.clips.empty(), "Cut did not remove the clip");
            dispatch(paste_notes);
            const auto& restored = state.view.project->tracks.back().clips;
            require(restored.size() == 2 && std::ranges::count(restored, riff_source, &MidiClip::source) == 1,
                    "Paste after cut did not restore the original pattern data");
            dispatch(paste_notes);
            require(state.view.project->tracks.back().clips.size() == 3 &&
                    std::ranges::count(state.view.project->tracks.back().clips, riff_source, &MidiClip::source) == 1,
                    "A second paste after cut linked instead of copying");
            const auto resolution = snap.getSelectedId();
            require(resolution != 5, "Unexpected snap state");
            require(keyPressed(juce::KeyPress('s', juce::ModifierKeys::altModifier, 0)) && snap.getSelectedId() == 5 &&
                    arrangement.snap == 0 && !arrangement.snap_bars, "Alt+S did not turn snapping off");
            dispatch(toggle_snap);
            require(snap.getSelectedId() == resolution, "Toggling snap did not restore the last resolution");

            // Automation mode: A shows envelopes, a click adds a volume point, a double-click removes it.
            require(keyPressed(juce::KeyPress('a', 0, 0)) && arrangement.automation, "A did not show automation");
            arrangement.reveal(target_track);
            const auto top = arrangement.row_of(target_track);
            require(top.has_value(), "Automation target row missing");
            const juce::Point<int> point{header_width + static_cast<int>(arrangement.timeline.x(ticks_per_quarter * 2)),
                                         *top + arrangement.lane_height / 2};
            arrangement.mouseDown(mouse(arrangement, point));
            arrangement.mouseUp(mouse(arrangement, point));
            const auto lane = [&]() -> const Automation* {
                const auto& automation = state.view.project->tracks.back().automation;
                return automation.empty() ? nullptr : &automation.front();
            };
            require(lane() && lane()->slot.value == 0 && lane()->parameter == "gain" && lane()->points.size() == 1 &&
                    lane()->points[0].at == Tick{arrangement.snapped(ticks_per_quarter * 2)},
                    "A click in automation mode did not add a volume point");
            // The value stays where it was clicked, so the point sits at the click height of its row.
            arrangement.reveal(target_track);
            const auto marked = arrangement.row_of(target_track).value_or(0);
            const juce::Point<int> placed{header_width + static_cast<int>(arrangement.timeline.x(lane()->points[0].at.value)),
                                          marked + arrangement.lane_height / 2};
            arrangement.mouseDown(mouse(arrangement, placed, 2));
            arrangement.mouseUp(mouse(arrangement, placed, 2));
            require(!lane(), "A double-click did not remove the automation point");
            dispatch(automation_view);
            require(!arrangement.automation, "Automation mode did not turn off");

            // Track heights and folders: Alt+Up grows the selected track, Alt+C compacts then hides subtracks.
            const auto child = state.commit({AddChildTrack{source_track, "Height Child"}}).front();
            const auto child_id = TrackId{child};
            state.selection.choose(source_track, {}, false);
            state.publish();
            arrangement.reveal(source_track);
            const auto height_of = [&](TrackId id) {
                const auto& list = state.view.project->tracks;
                return arrangement.track_height(static_cast<int>(std::ranges::find(list, id, &Track::id) - list.begin()));
            };
            const auto height_before = height_of(source_track);
            require(keyPressed(juce::KeyPress(juce::KeyPress::upKey, juce::ModifierKeys::altModifier, 0)) &&
                    height_of(source_track) > height_before, "Alt+Up did not make the selected track taller");
            require(keyPressed(juce::KeyPress(juce::KeyPress::downKey, juce::ModifierKeys::altModifier, 0)) &&
                    height_of(source_track) == height_before, "Alt+Down did not restore the track height");
            require(height_of(child_id) == arrangement.lane_height, "A new subtrack does not use the default height");
            require(keyPressed(juce::KeyPress('c', juce::ModifierKeys::altModifier, 0)) &&
                    height_of(child_id) == Arrangement::compact_height, "Alt+C did not compact the folder");
            require(keyPressed(juce::KeyPress('c', juce::ModifierKeys::altModifier, 0)) && height_of(child_id) == 0 &&
                    arrangement.row_of(child_id) == arrangement.row_of(target_track), "Alt+C did not collapse the folder");
            require(image(*this, run.getChildFile("collapsed-folder.png"), 1.0f), "Cannot capture the collapsed folder");
            arrangement.reveal(child_id);
            require(height_of(child_id) == arrangement.lane_height, "Revealing a subtrack did not open its folder");
            const auto resize_edge = *arrangement.row_of(source_track) + height_of(source_track) - 2;
            arrangement.mouseDown(mouse(arrangement, {40, resize_edge}));
            arrangement.mouseDrag(mouse(arrangement, {40, resize_edge + 30}, 1, {40, resize_edge}, true));
            arrangement.mouseUp(mouse(arrangement, {40, resize_edge + 30}, 1, {40, resize_edge}, true));
            require(height_of(source_track) == height_before + 30, "Dragging the header edge did not resize the track");
            require(image(*this, run.getChildFile("track-heights.png"), 1.0f), "Cannot capture track heights");
            dispatch(reset_track_layout);
            require(height_of(source_track) == arrangement.lane_height, "Reset did not restore the default height");
            state.commit({RemoveTrack{child_id}});

            {
                // ROUTE-005: roles and relations follow the selected track, and a proposal of an agent is decided here.
                const auto first = state.view.project->tracks.front().id, last = state.view.project->tracks.back().id;
                state.selection.choose(first, {}, false);
                state.publish();
                require(keyPressed(juce::KeyPress('k', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::altModifier, 0)) &&
                        relations_window && relations_panel, "Ctrl+Alt+K did not open Roles and Relations");
                require(relations_panel->visible_relations() == 0, "Unrelated tracks have relations");
                const auto press = [&](const char* title) {
                    auto* button = control<juce::Button>(*relations_panel, title);
                    require(button && button->isEnabled(), title);
                    button->onClick();
                };
                press("Role microphone");
                require(state.view.project->tracks.front().role == TrackRole::microphone, "The role lamp did not change the track");
                state.commit({AddRelation{RelationKind::same_source, first, last, RelationState::proposed, RelationAuthor::agent, "Same guitar"}});
                require(relations_panel->visible_relations() == 1 && relations_panel->details().contains("Agent") &&
                        relations_panel->details().contains("Same guitar"), "The proposal of an agent is not listed");
                press("Relation confirmed");
                require(state.view.project->relations.back().state == RelationState::confirmed, "The lamp did not confirm the relation");
                relations_panel->choose(5, last);
                press("Add relation");
                const auto& bleed = state.view.project->relations.back();
                require(bleed.kind == RelationKind::bleed && bleed.from == last && bleed.to == first && bleed.author == RelationAuthor::musician,
                        "Picks Up did not add bleed from the other track");
                require(image(*relations_window, run.getChildFile("relations.png"), 1.0f), "Cannot capture Roles and Relations");
                press("Remove relation");
                require(state.view.project->relations.size() == 1, "Remove did not remove the selected relation");
                relations_window.reset();
                relations_panel = nullptr;
                for (int edit = 0; edit < 5; ++edit) dispatch(undo);
                require(state.view.project->relations.empty() && state.view.project->tracks.front().role == TrackRole::none,
                        "Each control must make one undo step");
            }

            // Versions: Ctrl+Alt+V opens the panel, checkpoints stack on the variant, an older version opens
            // as unsaved changes and a new variant starts from it.
            require(keyPressed(juce::KeyPress('v', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::altModifier, 0)) &&
                    versions_window && versions_panel, "Ctrl+Alt+V did not open Versions");
            versions_panel->type("Arranged");
            versions_panel->save_checkpoint("Arranged");
            require(versions_panel->visible_checkpoints() == 1, "Saving a checkpoint did not list it");
            state.commit({AddTrack{"Version extra"}});
            require(keyPressed(juce::KeyPress('s', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::altModifier, 0)) &&
                    versions_panel->visible_checkpoints() == 2, "Ctrl+Alt+S did not add a checkpoint");
            // #280: a panel of the workspace, so that closing it can never minimise KJ.
            require(versions_window->getParentComponent() == this && !versions_window->isOnDesktop(), "Versions is a window of the system");
            auto* list = control<juce::ListBox>(*versions_window, "Checkpoints of this variant, newest first");
            require(list != nullptr, "Versions has no list");
            versions_panel->select(1);
            const auto older = versions_panel->selected()->id;
            auto* row = list->getComponentAt(list->getRowPosition(1, true).getCentre());
            require(row && row != list, "The older version has no row");
            row->mouseDoubleClick(mouse(*row, {20, 10}, 2));
            // The ID counters stay raised, so that new entities never reuse an ID of the version that was open.
            require(state.writer()->holds(older, *state.view.project) && state.dirty() && state.writer(),
                    "Opening a version did not restore it as unsaved changes");
            require(versions_panel->visible_checkpoints() == 2, "Opening an unchanged state added a checkpoint");
            const auto opened = older;
            versions_panel->type("Sparse");
            versions_panel->new_variant("Sparse", {});
            const auto stored = state.writer()->versions();
            require(stored.current == "Sparse" && stored.variants.size() == 2 && stored.checkpoints.size() == 2 &&
                    stored.variants.back().head == opened, "A new variant did not start from the open version");
            require(image(*versions_window, run.getChildFile("versions.png"), 1.0f), "Cannot capture Versions");
            // HISTORY-006: the switch is one undo step in the same session.
            const auto session = state.generation;
            versions_panel->select_variant("Main");
            require(state.view.project->tracks.back().name == "Version extra", "Switching variant did not open its latest version");
            require(state.generation == session && state.step_name(false) == "Variant: Main", "Switching variant restarted the session");
            dispatch(undo);
            require(state.writer()->versions().current == "Sparse" &&
                    state.view.project->tracks.back().name != "Version extra", "Undo did not return to the variant");
            dispatch(redo);
            require(state.writer()->versions().current == "Main" && state.view.project->tracks.back().name == "Version extra",
                    "Redo did not switch the variant again");
            versions_window.reset();
            versions_panel = nullptr;
            // The switch beside the project name does the same without the window.
            const auto extent = getBounds();
            const auto current = [&] { return state.writer()->versions().current; };
            const auto pressed = [&](int x) {
                const auto at = juce::Point<float>(static_cast<float>(x), 9.0f);
                const auto now = juce::Time::getCurrentTime();
                song_switch.mouseUp({juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys::leftButtonModifier, 1.0f,
                                     0.0f, 0.0f, 0.0f, 0.0f, &song_switch, &song_switch, now, at, now, 1, false});
            };
            {
                SongSwitch alone(theme);
                VersionHistory one;
                one.variants = {{"Main", {}}};
                one.current = "Main";
                alone.show(one, false);
                require(!alone.isVisible(), "A song with one variant shows a switch"); // UX-011
                one.variants.push_back({"Variant 2", {}});
                alone.show(one, false);
                require(alone.isVisible(), "A song with two variants shows no switch");
            }
            pressed(song_switch.getWidth() - 4);
            require(current() == "Sparse" && state.step_name(false) == "Variant: Sparse", "The next arrow did not change the variant");
            pressed(4);
            require(current() == "Main" && state.view.project->tracks.back().name == "Version extra", "The previous arrow did not return");
            const auto place = song_switch.getBounds();
            state.commit({AddTrack{"Only in Main"}});
            require(song_switch.getBounds() == place, "The song switch moved with an edit");
            const auto main_head = [&] {
                const auto history = state.writer()->versions();
                return std::ranges::find(history.variants, "Main", &Variant::name)->head;
            };
            const auto sound = state.view.project;
            song_switch.create();
            require(current() == "Variant 3" && state.view.project == sound, "A new variant changed the music");
            require(state.writer()->holds(main_head(), *sound), "The variant left behind lost its latest changes");
            state.commit({AddTrack{"Only in Variant 3"}});
            require(!state.writer()->holds(main_head(), *state.view.project), "An edit of the new variant reached the one before");
            require(song_switch.menu().getNumItems() == 6, "The list does not offer every variant and action");
            for (const auto width : {1000, 1280, 1920}) {
                setSize(width, 800);
                require(song_switch.getWidth() >= SongSwitch::compact_width && project_title.getWidth() >= 40 &&
                            project_title.getRight() <= song_switch.getX() && song_switch.getRight() <= layout_choice.getX() + 4,
                        "The song switch does not fit beside the project name");
                require(image(*this, run.getChildFile("song-switch-" + juce::String(width) + ".png"), 1.0f), "Cannot capture the song switch");
            }
            setBounds(extent);
            song_switch.step(true); // Around the end.
            require(current() == "Main" && state.view.project->tracks.back().name == "Only in Main", "The switch did not go around the end");
            {
                // The entries of the computer and not of a track.
                const auto index = getMenuBarNames().indexOf("Options");
                require(index > 0, "There is no Options menu");
                std::set<int> found;
                const auto options = getMenuForIndex(index, {});
                for (juce::PopupMenu::MenuItemIterator item(options, true); item.next();) found.insert(item.getItem().itemID);
                require(found.contains(settings_view) && found.contains(devices), "Options misses a setting");
            }
        }
        {
            // VARIANT-002: V tries a variant of a range or a track, T switches, O hears Original without a change.
            const auto before = state.view.project;
            const auto view = std::exchange(arrangement.timeline, Timeline{});
            const auto automation = std::exchange(arrangement.automation, false);
            const TrackId band{state.commit({AddTrack{"Band"}}).front()};
            state.commit({AddClip{band, "Verse", {0}, {3840}}, AddClip{band, "Chorus", {3840}, {3840}}});
            const auto track = [&]() -> const Track& { return *std::ranges::find(state.view.project->tracks, band, &Track::id); };
            const auto index = [&] { return *arrangement.index_of(band); };
            const auto key = [&](char value, int modifiers = 0) { return keyPressed(juce::KeyPress(value, modifiers, 0)); };
            for (const auto id : {track().clips[0].id, track().clips[1].id}) state.commit({AddNote{id, {{0}, {960}, 60, 100}}});
            state.selection.choose(band, {}, false);
            state.selection.piano = false;
            state.publish();
            arrangement.time_selection.reset();
            arrangement.reveal(band);
            arrangement.set_track_height(band, 48);
            arrangement.reveal(band);
            require(!arrangement.track_switch(index()), "A track with one version shows a switch");
            const auto press = [&](juce::Point<int> at) {
                arrangement.mouseDown(mouse(arrangement, at));
                arrangement.mouseUp(mouse(arrangement, at));
            };
            // A range.
            const auto original = track().clips[1];
            arrangement.time_selection = std::pair{Tick{3840}, Tick{7680}};
            require(key('v'), "V is not a key of the arrangement");
            require(state.view.project->parts.size() == 1 && state.view.project->parts[0].start == Tick{3840} && track().clips[1] == original,
                    "V did not try a variant of the range");
            const auto part = [&]() -> const Part& { return *std::ranges::find(state.view.project->parts, band, &Part::track); };
            const auto variant = part().active;
            const auto place = arrangement.part_switch(part(), index());
            require(variant.value && place && !arrangement.track_switch(index()), "The part shows no switch");
            state.commit({RemoveClip{track().clips[1].id}});
            require(image(*this, run.getChildFile("part-variant.png"), 1.0f), "Cannot capture a part with a variant");
            const auto edited = state.view.revision;
            hear_original('o');
            require(heard_original && sounding() != state.view.project && state.view.revision == edited, "O does not play Original apart from the project");
            const auto& heard = *std::ranges::find(sounding()->tracks, band, &Track::id);
            require(heard.clips.size() == 2 && track().clips.size() == 1, "O does not play what Original holds");
            require(image(*this, run.getChildFile("part-original.png"), 1.0f), "Cannot capture Original while it is heard");
            stop_original();
            require(sounding() == state.view.project && state.view.revision == edited, "Releasing O did not return to the variant");
            arrangement.time_selection.reset();
            press({place->getRight() - 4, place->getCentreY()});
            require(part().active.value == 0 && track().clips.size() == 2 && track().clips[1] == original, "The arrow did not choose Original");
            require(key('t') && part().active == variant && key('t', juce::ModifierKeys::shiftModifier) && !part().active.value,
                    "T and Shift+T did not switch the chosen part");
            dispatch(undo);
            require(state.view.revision > edited && part().active == variant, "Consecutive switches are more than one undo step");
            // The whole track, which the header shows.
            state.selection.choose(band, {}, false);
            state.publish();
            arrangement.try_variant(whole_track(band));
            const auto header = arrangement.track_switch(index());
            require(header && state.view.project->part_variants.size() == 2, "The track shows no switch for its new variant");
            press({header->getX() + 4, header->getCentreY()});
            require(std::ranges::all_of(state.view.project->parts, [](const Part& each) { return !each.active.value; }) && track().clips.size() == 2,
                    "The header did not choose Original on the whole track");
            require(arrangement.variant_menu(whole_track(band)).getNumItems() >= 4, "The list of a track misses a variant or an action");
            require(image(*this, run.getChildFile("track-variant.png"), 1.0f), "Cannot capture a track with a variant");
            const Command away = PutAwayVariant{state.view.project->part_variants.back().id, true};
            state.commit(std::span(&away, 1), state.view.revision);
            require(!arrangement.track_switch(index()), "A variant that was put away is still offered");
            while (state.view.project->tracks != before->tracks || !state.view.project->parts.empty()) dispatch(undo);
            arrangement.timeline = view;
            arrangement.automation = automation;
        }
        {
            // VARIANT-002 (ADR-135): a section of the SECTIONS lane has the switch for every track and the pattern row.
            const auto before = state.view.project;
            const auto view = std::exchange(arrangement.timeline, Timeline{});
            const TrackId bass{state.commit({AddTrack{"Bass line"}}).front()}, drums{state.commit({AddTrack{"Drum line"}}).front()},
                empty{state.commit({AddTrack{"Empty"}}).front()};
            state.commit({AddClip{bass, "Bass", {0}, {15360}}, AddClip{drums, "Fill", {7680}, {7680}}});
            const PatternId beat{state.commit({AddPattern{"Beat", {3840}}}).front()};
            state.commit({AddPatternLane{beat, drums, "Kick"}, PlacePattern{beat, {7680}}});
            const MarkerId drop{state.commit({AddMarker{"Drop", {7680}, {7680}}}).front()};
            const auto marker = [&]() -> const Marker& { return *std::ranges::find(state.view.project->markers, drop, &Marker::id); };
            const auto choice = [&] { return section_choice(*state.view.project, place_of(marker())); };
            const auto key = [&](char value, int modifiers = 0) { return keyPressed(juce::KeyPress(value, modifiers, 0)); };
            const auto press = [&](juce::Point<int> at) {
                arrangement.mouseDown(mouse(arrangement, at));
                arrangement.mouseUp(mouse(arrangement, at));
            };
            arrangement.time_selection.reset();
            state.selection.pattern = beat;
            state.publish();
            require(!arrangement.section_switch(marker()), "A section with one version shows a switch");
            arrangement.try_variant(place_of(marker()));
            const auto place = arrangement.section_switch(marker());
            require(place && state.view.project->part_variants.back().name == "Drop 2" && choice().active == state.view.project->part_variants.back().id,
                    "The section shows no switch for its new variant");
            require(marker().start == Tick{7680} && state.view.project->parts.size() == state.view.project->tracks.size() + 1,
                    "The variant of the section does not cover every track and the pattern row");
            const auto variant = *choice().active;
            require(state.selection.pattern != beat && state.view.project->pattern_placements.back().pattern == state.selection.pattern,
                    "The Channel Rack still shows the pattern of Original");
            const auto shown = [&](TrackId id) {
                return std::ranges::count_if(state.view.project->parts, [&](const Part& part) { return part.track == id && stands_alone(*state.view.project, part); });
            };
            require(!shown(bass) && !shown(drums) && !shown(pattern_row), "The tracks repeat the switch of the section");
            const auto fill = std::ranges::find(state.view.project->tracks, drums, &Track::id)->clips.front().id;
            state.commit({RemoveClip{fill}});
            require(image(*this, run.getChildFile("section-variant.png"), 1.0f), "Cannot capture a section with a variant");
            press({place->getX() + 4, place->getCentreY()});
            require(choice().active == VariantId{} && state.selection.pattern == beat &&
                        std::ranges::find(state.view.project->tracks, drums, &Track::id)->clips.size() == 1, "The arrow did not choose Original for the section");
            require(key('t') && choice().active == variant && key('t', juce::ModifierKeys::shiftModifier) && !choice().active->value,
                    "T and Shift+T did not switch the section");
            // One track goes its own way.
            arrangement.choose_variant({{drums}, marker().start, marker().length}, variant);
            require(!choice().active && shown(drums) && shown(bass) && !shown(empty), "The section does not show a mix with a switch on each track that plays");
            require(image(*this, run.getChildFile("section-mix.png"), 1.0f), "Cannot capture a section that plays a mix");
            const auto now = arrangement.section_switch(marker());
            require(now.has_value(), "A section that plays a mix has no switch");
            press({now->getX() + 4, now->getCentreY()});
            press({now->getX() + 4, now->getCentreY()});
            require(choice().active.has_value(), "The arrows do not leave the mix");
            // A click on the section selects it, and V tries another variant of it.
            press({arrangement.section_switch(marker())->getX() - 12, now->getCentreY()});
            require(arrangement.time_selection && key('v') && choice().offered.size() == 3 && state.view.project->part_variants.back().name == "Drop 3",
                    "V did not try a variant of the section that was clicked");
            require(arrangement.variant_menu(place_of(marker())).getNumItems() >= 5, "The list of a section misses a variant or an action");
            // The tray (ADR-136): the name opens a card for each version, and every button is an operation.
            const auto middle = *arrangement.section_switch(marker());
            press(middle.getCentre());
            require(tray->isVisible() && tray->place() == place_of(marker()) && tray->versions().size() == 3, "The name of a variant did not open the versions");
            const auto card = [&](std::size_t i) -> VariantTray::Card& { return *tray->versions()[i]; };
            require(card(0).name == "Original" && card(1).name == "Drop 2" && card(2).heard && !card(0).heard, "The cards do not show what plays");
            require(card(1).words.contains("-1 ") || card(1).words == "Same as Original", "A card does not tell the difference from Original");
            card(1).mouseMove(mouse(card(1), {60, 30}));
            require(card(1).rename.isVisible() && card(1).away.isVisible() && card(1).compare.isVisible() && !card(2).rename.isVisible(),
                    "The buttons do not come up on the card that is pointed at");
            require(image(*this, run.getChildFile("versions-tray.png"), 1.0f), "Cannot capture the versions");
            card(1).mouseUp(mouse(card(1), {60, 30}));
            require(choice().active == variant && card(1).heard, "A click on a card did not choose the version");
            require(card(1).colours().getNumItems() == static_cast<int>(ItemProperties::colours.size()), "A version has no choice of colour");
            state.commit({SetVariantColour{variant, 0xd9534f}});
            require(card(1).colour == juce::Colour(0xffd9534f), "The card does not show the colour of its version");
            card(2).away.onClick();
            require(tray->versions().size() == 2 && choice().active == variant && choice().away.size() == 1, "Put Away changed what plays or kept the card");
            state.selection.choose(drums, {}, false);
            const auto on_track = tray->place_in(VariantTray::Scope::track);
            require(on_track && *on_track == whole_track(drums) && tray->place_in(VariantTray::Scope::part), "The section offers no track and no part");
            hear_original('o');
            require(heard_original && card(0).heard && !card(1).heard, "The lamp does not follow Original while it is heard");
            stop_original();
            press(middle.getCentre());
            require(!tray->isVisible(), "A second click on the name did not close the versions");
            state.selection.pattern = {};
            arrangement.time_selection.reset();
            while (state.view.project->tracks != before->tracks || !state.view.project->parts.empty() || state.view.project->markers != before->markers) dispatch(undo);
            arrangement.timeline = view;
        }
        {
            // UX-011: a strip shows what is in use. The rest comes back when it is selected or pinned, in the same place.
            const auto before = state.view.project;
            const bool full = show_mixer;
            if (!show_mixer) dispatch(mixer_view);
            const TrackId calm{state.commit({AddTrack{"Calm"}}).front()}, chosen{state.commit({AddTrack{"Chosen"}}).front()};
            const auto choose = [&](TrackId id) {
                state.selection.choose(id, {}, false);
                state.publish();
            };
            choose(chosen);
            const auto strip = [&](const juce::String& name) {
                juce::Component* found{};
                const auto search = [&](const auto& self, juce::Component& parent) -> void {
                    for (auto* child : parent.getChildren()) {
                        if (auto* button = dynamic_cast<juce::TextButton*>(child); button && button->getTitle().endsWith(name)) found = &parent;
                        self(self, *child);
                    }
                };
                search(search, mixer);
                require(found, "A track has no strip");
                return found;
            };
            const auto shows = [&](const juce::String& name) {
                std::array<bool, 3> shown{};
                for (auto* child : strip(name)->getChildren()) {
                    if (dynamic_cast<ChainButton*>(child)) shown[0] = child->isVisible();
                    if (child->getTitle().startsWith("Output: ")) shown[1] = child->isVisible();
                    if (child->getTitle() == "Invert polarity") shown[2] = child->isVisible();
                }
                return shown;
            };
            using Shown = std::array<bool, 3>;
            require(shows("Calm") == Shown{} && shows("Chosen") == Shown{true, true, true}, "Only the selected strip should show every control");
            require(image(*this, run.getChildFile("mixer-calm.png"), 2.0f), "Cannot capture the calm mixer");
            auto* polarity = control<juce::Button>(*strip("Calm"), "Invert polarity");
            const auto place = polarity->getBounds();
            choose(calm);
            require(shows("Calm") == Shown{true, true, true} && polarity->getBounds() == place, "A selected strip does not show its controls in place");
            choose(chosen);
            state.commit({AddInsert{calm.value, "kj.filter", 0}});
            require(shows("Calm") == Shown{true, false, false}, "A strip hides the effects that it has");
            {
                state.commit({SetTrackPolarity{calm, true}});
                const auto bus = GroupId{state.commit({AddGroup{"Bus"}}).front()};
                state.commit({SetOutput{calm, bus}});
                require(shows("Calm") == Shown{true, true, true}, "A strip hides an output or a polarity that differs from the usual");
                dispatch(undo);
                dispatch(undo);
                dispatch(undo);
                dispatch(undo);
            }
            require(shows("Calm") == Shown{}, "A strip shows controls that are not in use");
            mixer.set_always({true, true, true, true});
            require(shows("Calm") == Shown{true, true, true}, "Pinned controls are not shown");
            require(Mixer::AlwaysShown::from(mixer.always_shown().bits()).bits() == 15, "The pinned controls are not kept");
            mixer.set_always({});
            // One window has every setting of a channel: a track, a group and the master.
            const auto look = [&](std::uint64_t channel, const juce::String& file) {
                show_channel(channel);
                require(channel_view && channel_panel.isVisible() && getLocalBounds().contains(channel_panel.getBounds()), "The window of a channel does not fit");
                require(image(channel_panel, run.getChildFile(file), 2.0f), "Cannot capture the window of a channel");
            };
            look(calm.value, "channel-track.png");
            require(control<juce::ComboBox>(*channel_view, "Output destination")->isVisible() && !control<juce::ComboBox>(*channel_view, "Signal path")->isVisible(),
                    "The window of a track misses its routing or can turn to another track");
            auto* pan = control<juce::Slider>(*channel_view, "Track pan");
            pan->setValue(-25, juce::sendNotificationSync);
            const auto panned = [&] { return std::ranges::find(state.view.project->tracks, calm, &Track::id)->mix.pan; };
            require(panned() == -250 && channel_view->channel == calm.value, "The window of a channel does not change its track");
            state.commit({AddInsert{calm.value, "kj.filter", 0}});
            require(channel_view->chain.title().endsWith("Calm"), "The window of a channel shows another chain");
            look(calm.value, "channel-track-effect.png");
            dispatch(undo);
            dispatch(undo);
            require(panned() == 0 && std::abs(control<juce::Slider>(*channel_view, "Track pan")->getValue()) < 0.001, "Undo does not reach the window of a channel");
            const auto bus = state.commit({AddGroup{"Bus"}}).front();
            look(bus, "channel-group.png");
            dispatch(undo);
            require(!channel_view && !channel_panel.isVisible(), "The window stays open for a channel that is gone");
            look(0, "channel-master.png");
            channel_panel.dismissed();
            require(!channel_view, "The window of a channel does not close");
            while (state.view.project->tracks != before->tracks) dispatch(undo);
            if (show_mixer != full) dispatch(mixer_view);
        }
        {
            // VARIANT-002 (ADR-128): each strip, the master and the whole mix have the switch for their sound.
            const auto before = state.view.project;
            if (!show_mixer) dispatch(mixer_view);
            const TrackId voice{state.commit({AddTrack{"Voice"}}).front()};
            state.commit({SetTrackGain{voice, -300}});
            state.selection.choose(voice, {}, false);
            state.selection.piano = false;
            state.publish();
            const auto track = [&]() -> const Track& { return *std::ranges::find(state.view.project->tracks, voice, &Track::id); };
            const auto key = [&](char value, int modifiers = 0) { return keyPressed(juce::KeyPress(value, modifiers, 0)); };
            const auto shown_switch = [&](std::optional<std::uint64_t> channel) {
                SoundSwitch* found{};
                const auto search = [&](const auto& self, juce::Component& parent) -> void {
                    for (auto* child : parent.getChildren()) {
                        if (auto* each = dynamic_cast<SoundSwitch*>(child); each && each->isVisible() && each->channel == channel) found = each;
                        self(self, *child);
                    }
                };
                search(search, mixer);
                return found;
            };
            const auto switch_of = [&](std::optional<std::uint64_t> channel) {
                auto* found = shown_switch(channel);
                require(found, "A channel has no switch for its sound");
                return found;
            };
            const auto press = [&](SoundSwitch& control, int x) {
                control.mouseUp(mouse(control, {x, control.getHeight() / 2}));
            };
            require(!shown_switch(voice.value) && !shown_switch(0) && !shown_switch(std::nullopt), "A channel with one sound shows a switch");
            require(key('v') && switch_of(voice.value)->several() && track().mix.gain == -300, "V did not try a sound of the channel");
            const auto sound = state.view.project->sounds.front().active;
            state.commit({SetTrackGain{voice, 200}});
            const auto edited = state.view.revision;
            hear_original('o');
            require(heard_original && state.view.revision == edited &&
                        std::ranges::find(sounding()->tracks, voice, &Track::id)->mix.gain == -300, "O does not play the Original sound");
            stop_original();
            require(sounding() == state.view.project && track().mix.gain == 200, "Releasing O did not return to the sound");
            press(*switch_of(voice.value), 4);
            require(track().mix.gain == -300 && !state.view.project->sounds.front().active.value, "The arrow did not choose the Original sound");
            require(key('t') && track().mix.gain == 200 && key('t', juce::ModifierKeys::shiftModifier) && track().mix.gain == -300,
                    "T and Shift+T did not switch the sound");
            dispatch(undo);
            require(track().mix.gain == 200 && state.view.project->sounds.front().active == sound, "Consecutive switches are more than one undo step");
            {
                // The settings in an open plug-in window stay with the sound that is left. Another client is refused instead.
                auto kept = std::exchange(editor_session, EditorSession{});
                bool captured{};
                editor_session.checkpoint = [&] { if (!std::exchange(captured, true)) state.commit({SetTrackGain{voice, 150}}); };
                press(*switch_of(voice.value), 4);
                editor_session.checkpoint = {};
                require(captured && track().mix.gain == -300, "A switch did not read the open editor first");
                require(key('t') && track().mix.gain == 150, "The settings of the open editor were lost with the switch");
                const auto owner = std::exchange(edited_track, voice);
                editor_session.phase = [] { return EditorPhase::open; };
                editor_session.differs = [] { return true; };
                const auto refused = [&](Command command) {
                    try { state.commit(std::span(&command, 1), state.view.revision); }
                    catch (const EditorConflict&) { return true; }
                    return false;
                };
                require(refused(SelectSound{{voice.value}, {}}) && refused(TrySound{{}, {}}), "A switch dropped the changes of an open editor");
                edited_track = owner;
                editor_session = std::move(kept);
                dispatch(undo);
                dispatch(undo);
                require(track().mix.gain == 200, "The sound did not return");
            }
            // The mix plays Original everywhere but here. That mix gets a name before the new one.
            mixer.try_sound(std::nullopt);
            auto* whole = switch_of(std::nullopt);
            const auto mixes = sound_choice(*state.view.project, std::nullopt);
            require(whole->several() && mixes.offered.size() == 3 && mixes.index() == 2 && track().mix.gain == 200, "The mix that played was not kept");
            state.commit({SetTrackGain{voice, -900}, SetMasterGain{-100}});
            press(*whole, 4);
            require(track().mix.gain == 200 && state.view.project->master_gain == before->master_gain, "The previous mix is not the one that played");
            press(*whole, whole->getWidth() - 4);
            require(track().mix.gain == -900 && state.view.project->master_gain == -100, "The next arrow did not change the whole mix");
            mixer.choose_sound(voice.value, sound);
            require(!sound_choice(*state.view.project, std::nullopt).active && whole->several(), "A mix of several variants takes the name of one");
            require(mixer.sound_menu(std::nullopt, sound_choice(*state.view.project, std::nullopt)).getNumItems() == 6, "The list of the mix misses a variant or an action");
            require(image(*this, run.getChildFile("mixer-sounds.png"), 1.0f), "Cannot capture the sounds in the mixer");
            {
                // VARIANT-004 (ADR-133): a change goes to the other version, and a value that was chosen there stays until its lamp is lit.
                const auto start = state.view.project;
                const auto other = [&] { return *sound_in_version(*state.view.project, voice.value, {}); };
                state.commit({SelectSound{{voice.value}, {}}}); // A step of its own, so that the undo steps below return to the start.
                state.commit({SetTrackGain{voice, -700}});
                mixer.choose_sound(voice.value, sound);
                state.commit({SetTrackGain{voice, -500}});
                state.commit({SetTrackPan{voice, 250}});
                mixer.send_changes(voice.value);
                require(send_window && send_panel && send_panel->visible_rows().size() == 4, "Send Changes does not list the changes");
                const auto& rows = send_panel->visible_rows();
                juce::String shown;
                for (std::size_t i = 0; i < rows.size(); ++i) shown << "\n" << rows[i].name << " = " << rows[i].value << (send_panel->is_lit(i) ? " lit" : "");
                require(rows[0].name == "Pan" && rows[0].value == "center  to  R 25.0" && send_panel->is_lit(0), "The last change is not first and lit");
                require(rows[1].name == "Volume" && rows[1].value == "2.00 dB  to  -5.00 dB" && rows[2].name == "Original" && rows[2].value == "-7.00 dB" && rows[3].value == "-9.00 dB" &&
                            !send_panel->is_lit(1) && !send_panel->is_lit(2), ("The own value of the other version is not shown:" + shown).toRawUTF8());
                require(image(*send_window, run.getChildFile("send-changes.png"), 1.0f), "Cannot capture Send Changes");
                control<juce::Button>(*send_panel, "Send")->onClick();
                require(other().pan == 250 && other().gain == -700 && track().mix.gain == -500, "The change was not sent alone");
                require(send_panel->visible_rows().size() == 3, "A change that was sent is still listed");
                send_panel->toggle(1);
                send_panel->submit();
                require(other().gain == -500 && send_panel->visible_rows().size() == 2, "The own value did not give way when it was asked to");
                dispatch(undo);
                require(other().gain == -700 && other().pan == 250, "Send Changes is not one undo step");
                send_window.reset();
                send_panel = nullptr;
                while (state.view.project->sounds != start->sounds || state.view.project->tracks != start->tracks) dispatch(undo);
            }
            {
                // VARIANT-004: the two mixes are rendered and heard side by side. Nothing in the project changes.
                const auto revision = state.view.revision;
                const auto song = state.view.project;
                const auto settle = [&] {
                    require(export_busy && active_compare, "The comparison does not render");
                    export_job.join();
                    finish_compare(active_compare); // No message loop runs here.
                    require(comparison && !export_busy && compare_bar.isVisible(), ("The comparison did not begin: " + status.getText()).toRawUTF8());
                };
                if (active_export) { // One that an earlier check began. No message loop ended it.
                    cancel_wave_export();
                    if (export_job.joinable()) export_job.join();
                    finish_wave_export(active_export);
                }
                const auto note = state.commit({AddClip{voice, "Compared", {}, {3840}}}).front();
                state.commit({AddNote{ClipId{note}, {{0}, {1920}, 60, 100}}});
                const auto compared = state.view.project;
                const auto selected = std::exchange(arrangement.time_selection, std::pair{Tick{0}, Tick{3840}}); // One bar: a debug build renders slowly.
                mixer.compare(SelectSound{{}, mixes.offered[1]}, "Mixed", "Mix 2");
                settle();
                require(comparison->task->range.start == Tick{0} && comparison->task->range.end == Tick{3840}, "The comparison ignores the time selection");
                require(comparison->heard == 1 && sounding() == comparison->music && sounding()->tracks.size() == 2 && state.view.project == compared,
                        "The comparison does not play the other mix");
                require(image(*this, run.getChildFile("compare.png"), 1.0f), "Cannot capture the comparison");
                const auto levels = std::pair{sounding()->tracks[0].mix.gain, sounding()->tracks[1].mix.gain};
                require(std::min(levels.first, levels.second) < 0 && std::max(levels.first, levels.second) == 0, "Level Match lowers nothing");
                require(key('t') && comparison->heard == 0 && !sounding()->tracks[0].mix.mute && sounding()->tracks[1].mix.mute, "T did not change the mix");
                compare_bar.set_match(false);
                require(sounding()->tracks[0].mix.gain == 0 && sounding()->tracks[1].mix.gain == 0, "Level Match stays on");
                auto* again = control<juce::TextButton>(compare_bar, "Render Again");
                require(again && !again->isVisible(), "Fresh renders are called old");
                state.commit({SetTrackGain{voice, -100}});
                require(again->isVisible() && comparison, "An edit does not mark the renders as old");
                again->onClick();
                settle();
                require(!again->isVisible() && !comparison->match, "Rendering again forgot Level Match");
                const auto edits = state.view.revision;
                compare_bar.keep();
                require(!comparison && !compare_bar.isVisible() && state.view.revision != edits && sounding() == state.view.project &&
                            sound_choice(*state.view.project, std::nullopt).active == mixes.offered[1], "The chosen mix was not taken");
                while (state.view.project->tracks != song->tracks || state.view.project->sounds != song->sounds) dispatch(undo);
                require(state.view.revision != revision, "The comparison test made no edit");
                arrangement.time_selection = selected;
            }
            {
                // ADR-134: the render of a version stays with the project, is heard alone and then beside what plays now.
                const auto song = state.view.project;
                const auto clip = state.commit({AddClip{voice, "Kept", {}, {1920}}}).front();
                state.commit({AddNote{ClipId{clip}, {{0}, {960}, 60, 100}}});
                const auto version = mixes.offered[1];
                mixer.keep_audio(version);
                require(export_busy && active_render, ("Keep Audio does not render: " + status.getText()).toRawUTF8());
                export_job.join();
                finish_audio_render(active_render); // No message loop runs here.
                const auto* kept = find_kept_audio(*state.view.project, version);
                require(kept && kept->time && state.view.project->tracks.size() == song->tracks.size(), ("The audio was not kept: " + status.getText()).toRawUTF8());
                mixer.hear_kept(version);
                auto* compare_now = control<juce::TextButton>(compare_bar, "Compare With Now");
                require(comparison && sounding()->tracks.size() == 1 && compare_now && compare_now->isVisible(), "The kept audio does not play alone");
                require(key('t') && comparison->heard == 1, "T leaves the only mix there is");
                require(image(*this, run.getChildFile("kept-audio.png"), 1.0f), "Cannot capture the kept audio");
                compare_now->onClick();
                require(export_busy && active_compare, "What plays now is not rendered");
                export_job.join();
                finish_compare(active_compare);
                require(comparison && sounding()->tracks.size() == 2 && comparison->task->mixes[1].lufs, ("The kept audio is not compared: " + status.getText()).toRawUTF8());
                require(image(*this, run.getChildFile("kept-compare.png"), 1.0f), "Cannot capture the kept audio beside the song");
                compare_bar.finish();
                state.commit(forget_commands(*state.view.project, version), state.view.revision);
                require(state.view.project->kept_audio.empty() && state.view.project->assets.size() == song->assets.size(), "The kept audio was not removed");
                while (state.view.project->tracks != song->tracks || state.view.project->kept_audio != song->kept_audio || state.view.project->assets.size() != song->assets.size()) dispatch(undo);
            }
            {
                // The smallest docked mixer has no line for it, so the switch takes the place of the output.
                const auto full = mixer.getBounds();
                mixer.set_docked(true);
                mixer.setBounds(full.withHeight(220));
                require(mixer.getLocalBounds().contains(mixer.getLocalArea(switch_of(voice.value), switch_of(voice.value)->getLocalBounds())),
                        "The smallest docked mixer hides the switch");
                require(image(mixer, run.getChildFile("mixer-sounds-docked.png"), 1.0f), "Cannot capture the sounds in the docked mixer");
                mixer.setBounds(full);
                mixer.set_docked(false);
            }
            while (state.view.project->tracks != before->tracks || !state.view.project->sounds.empty()) dispatch(undo);
            if (show_mixer) dispatch(mixer_view);
        }
        {
            // #148: Ctrl+Alt+R opens the Render window, which writes the chosen format and reports the result.
            const auto wait = [this] {
                if (export_job.joinable()) export_job.join();
                if (active_export) finish_wave_export(active_export); // No message loop runs here.
                refresh_render();
            };
            wait();
            const auto renders = run.getChildFile("renders");
            require(renders.createDirectory().wasOk(), "Cannot create the render folder");
            state.commit({AddMarker{"Drop A", {1920}, {1920}}});
            const auto rendered = state.view.project;
            require(keyPressed(juce::KeyPress('r', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::altModifier, 0)) &&
                    render_view && render_panel, "Ctrl+Alt+R did not open Render");
            const auto click = [this](const char* name) {
                auto* button = control<juce::Button>(*render_panel, name);
                require(button && button->isEnabled(), ("A Render control is missing or disabled: " + juce::String(name) + ". " + render_panel->summary()).toRawUTF8());
                button->onClick();
            };
            require(image(*render_panel, run.getChildFile("render-ready.png"), 2.0f), "Cannot capture Render");
            render_panel->set_folder(renders);
            for (const auto* name : {"SECTION", "24-BIT", "44.1 kHz", "CUT AT THE END", "KEEP BOTH"}) click(name);
            control<juce::TextEditor>(*render_panel, "File name")->setText("Drop", juce::sendNotificationSync);
            for (int i = 0; i < 2; ++i) {
                click("Render");
                require(export_busy && render_panel->file_name() == "Drop",
                        ("Render did not start: " + render_panel->summary()).toRawUTF8());
                wait();
            }
            juce::MemoryBlock bytes;
            require(renders.getNumberOfChildFiles(juce::File::findFiles) == 2 &&
                    renders.getChildFile("Drop 2.wav").loadFileAsData(bytes), "Keep both did not number the second file");
            const auto* header = static_cast<const char*>(bytes.getData());
            const TempoIndex clock{rendered->tempos, 44'100};
            require(juce::ByteOrder::littleEndianShort(header + 34) == 24 && juce::ByteOrder::littleEndianInt(header + 24) == 44'100 &&
                    bytes.getSize() == 44 + 6 * (clock.frame({3840}).value - clock.frame({1920}).value),
                    "The rendered file does not have the chosen format and length");
            require(control<juce::TextButton>(*render_panel, "Show in Folder")->isVisible(), "The result offers no folder");
            click("32-BIT FLOAT");
            require(!control<juce::Button>(*render_panel, "Dither")->isEnabled(), "Dither stayed available for a float file");
            require(render_settings.sample_rate == 44'100 && render_settings.options.samples == WaveSamples::float32 &&
                    render_settings.folder == renders, "Render did not remember its settings");
            require(state.view.project == rendered, "Rendering changed the project");
            {
                // ADR-073: Solo reaches the file only on request.
                auto* apply = control<juce::Button>(*render_panel, "Apply Solo");
                require(apply && !apply->isEnabled(), "Apply Solo is available without a soloed track");
                const auto listened = rendered->tracks.front().id;
                state.commit({SetTrackSolo{listened, true}});
                refresh_render();
                require(apply->isEnabled() && !apply->getToggleState() && !render_panel->summary().contains("only"),
                        "Solo changed the export without being asked");
                click("Apply Solo");
                require(render_settings.options.solo && render_panel->summary().contains("The file will hold only"),
                        "The Render window does not say what Solo leaves out");
                require(image(*render_panel, run.getChildFile("render-solo.png"), 2.0f), "Cannot capture Render with Solo");
                click("Apply Solo");
                state.commit({SetTrackSolo{listened, false}});
                refresh_render();
            }
            for (const auto* name : {"WHOLE PROJECT", "24-BIT", "48 kHz", "STOP WHEN SILENT"}) click(name);
            click("Render");
            wait();
            const bool was_dark = dark;
            for (const bool shade : {true, false}) {
                dark = shade;
                change_theme();
                require(image(*render_panel, run.getChildFile(shade ? "render-dark.png" : "render-light.png"), 2.0f),
                        "Cannot capture the Render result");
            }
            dark = was_dark;
            change_theme();
            const auto first = state.view.project->tracks.front();
            state.commit({SetTrackMute{first.id, true}});
            refresh_render();
            click("WHOLE PROJECT");
            require(render_panel->summary().contains(juce::String(first.name)), "Render did not name the muted track");
            require(image(*render_panel, run.getChildFile("render-muted.png"), 2.0f), "Cannot capture the muted warning");
            // #149: separate tracks, written to a new folder that never replaces one.
            state.commit({SetTrackMute{first.id, false}});
            refresh_render();
            const auto single_width = render_panel->getWidth();
            for (const auto* name : {"SEPARATE TRACKS", "BOTH", "CUT AT THE END"}) click(name);
            require(render_panel->getWidth() > single_width, "Separate tracks did not open the track list");
            control<juce::TextEditor>(*render_panel, "Folder name")->setText("Stems", juce::sendNotificationSync);
            click("None");
            require(!control<juce::Button>(*render_panel, "Render")->isEnabled(), "Render stayed available without a track");
            click("Suggested");
            const auto plan = plan_track_export(*state.view.project, render_panel->track_options());
            require(plan.files.size() >= 2, "Both effects choices gave fewer than two files");
            require(!control<juce::Button>(*render_panel, "REPLACE")->isEnabled(), "A folder of tracks could be replaced");
            for (int i = 0; i < 2; ++i) {
                click("Render");
                require(export_busy, ("The track render did not start: " + render_panel->summary()).toRawUTF8());
                wait();
            }
            for (const auto* name : {"Stems", "Stems 2"}) {
                const auto files = renders.getChildFile(name).findChildFiles(juce::File::findFiles, false);
                require(files.size() == static_cast<int>(plan.files.size()), "A track render has missing or extra files");
                for (const auto& file : files)
                    require(file.getSize() == files[0].getSize(), "The separate files differ in length");
            }
            for (const bool shade : {true, false}) {
                dark = shade;
                change_theme();
                require(image(*render_panel, run.getChildFile(shade ? "render-tracks-dark.png" : "render-tracks-light.png"), 2.0f),
                        "Cannot capture the separate tracks");
            }
            dark = was_dark;
            change_theme();
            // #287: one mix for each variant. The project does not change.
            click("VERSIONS");
            require(!control<juce::Button>(*render_panel, "Render")->isEnabled() && render_panel->summary().contains("no variants"),
                    "Render does not say that the song has no variants");
            const auto plain = state.view.project;
            state.commit({TrySound{{}, "Vocal Up"}, SetMasterGain{-200}});
            state.commit({TrySound{{0}, "Loud Master"}, SetMasterGain{-100}});
            refresh_render();
            const auto offered = state.view.project;
            require(render_panel->version_choice().size() == 2 && render_panel->file_name() == "Stems", "The mixes are not the suggested versions");
            control<juce::TextEditor>(*render_panel, "Folder name")->setText("Mixes", juce::sendNotificationSync);
            click("None");
            require(!control<juce::Button>(*render_panel, "Render")->isEnabled(), "Render stayed available without a version");
            click("All");
            require(render_panel->version_choice().size() == 3, "All left a version out");
            click("Render");
            require(export_busy, ("The versions did not start: " + render_panel->summary()).toRawUTF8());
            wait();
            require(state.view.project == offered && render_panel->summary().contains("3 versions"), render_panel->summary().toRawUTF8());
            const auto mixes = renders.getChildFile("Mixes").findChildFiles(juce::File::findFiles, false, "*Vocal Up.wav");
            require(mixes.size() == 1 && renders.getChildFile("Mixes").getNumberOfChildFiles(juce::File::findFiles) == 3,
                    "The render of versions has missing or extra files");
            for (const bool shade : {true, false}) {
                dark = shade;
                change_theme();
                require(image(*render_panel, run.getChildFile(shade ? "render-versions-dark.png" : "render-versions-light.png"), 2.0f),
                        "Cannot capture the versions");
            }
            dark = was_dark;
            change_theme();
            while (state.view.project->sounds != plain->sounds) state.history(false);
            refresh_render();
            click("MASTER MIX");
            require(render_panel->getWidth() == single_width, "The master mix kept the track list open");
            render_panel = nullptr;
            render_view.reset();
            state.history(false);
        }
        {
            // #152: Render to Audio turns the selected track into an audio item, in one undo step.
            const auto wait = [this] {
                if (export_job.joinable()) export_job.join();
                if (active_render) finish_audio_render(active_render); // No message loop runs here.
            };
            const auto click = [this](const char* name) {
                auto* button = control<juce::Button>(*audio_render_panel, name);
                require(button && button->isEnabled(), (juce::String("Render to Audio cannot click ") + name).toRawUTF8());
                button->onClick();
            };
            const auto before = state.view.project;
            const auto source = std::ranges::find_if(before->tracks, [](const Track& each) { return !each.clips.empty(); });
            require(source != before->tracks.end(), "No track to render");
            state.selection.choose(source->id, source->clips.front().id, false);
            state.publish();
            require(arrangement.render_audio != nullptr, "The arrangement menus cannot render to audio");
            arrangement.render_audio(source->id, true);
            require(audio_render_view && audio_render_panel && audio_render_panel->request().items.size() == 1,
                    "Render to Audio did not start from the selected clip");
            click("ALL");
            click("CUT AT THE END");
            const bool was_dark = dark;
            for (const bool shade : {true, false}) {
                dark = shade;
                change_theme();
                require(image(*audio_render_panel, run.getChildFile(shade ? "render-to-audio-dark.png" : "render-to-audio-light.png"), 2.0f),
                        "Cannot capture Render to Audio");
            }
            dark = was_dark;
            change_theme();

            click("Render");
            require(export_busy && active_render && export_cancel.isVisible(),
                    ("Render to Audio did not start: " + audio_render_panel->summary()).toRawUTF8());
            export_cancel.onClick();
            wait();
            require(state.view.project == before && !export_busy && audio_render_panel->summary().startsWith("Cancelled"),
                    "A cancelled render changed the project");

            click("Render");
            const auto task = active_render;
            // Editing goes on while it renders.
            state.commit({SetTrackPan{source->id, source->mix.pan ? 0 : 100}});
            const auto edited = state.view.project;
            wait();
            require(task->state == AudioRenderTask::State::completed, ("Render to Audio failed: " + juce::String(task->error)).toRawUTF8());
            const auto& made = *state.view.project;
            const auto added = std::ranges::find(made.tracks, TrackId{task->track}, &Track::id);
            const auto original = std::ranges::find(made.tracks, source->id, &Track::id);
            require(added != made.tracks.end() && added->regions.size() == 1 && added->regions.front().asset == task->asset &&
                    added->regions.front().start == task->audio.ticks.start && original->mix.mute && added == original + 1,
                    "The rendered audio is not beside its muted original");
            require(state.selection.regions.contains({task->region}), "The new audio item is not selected");
            require(image(*this, run.getChildFile("render-to-audio-result.png"), 1.0f), "Cannot capture the rendered track");
            require(image(*audio_render_panel, run.getChildFile("render-to-audio-done.png"), 2.0f), "Cannot capture the outcome");
            state.history(false);
            require(state.view.project->tracks == edited->tracks && state.view.project->assets == edited->assets, "One undo did not remove the audio, its track and the mute");
            state.history(false);
            audio_render_panel = nullptr;
            audio_render_view.reset();
        }
        {
            // #128: the plug-in folders are listed with their state and edited through the host.
            using State = SearchedFolder::State;
            const auto user = plugin_host;
            std::vector<SearchedFolder> folders{{"C:\\Program Files\\Common Files\\VST3", {}, true, State::found, 41},
                {"C:\\Users\\Musician\\AppData\\Local\\Programs\\Common\\VST3", "Not found", true, State::missing, 0},
                {"D:\\Plug-ins\\Synths", {}, false, State::found, 12},
                {"E:\\Studio disk\\VST3", "Not found. It may be renamed, moved or on a disconnected drive", false, State::missing, 0},
                {"D:\\Archive", "Only partly searched: over 65,536 files. Choose a smaller folder", false, State::incomplete, 7}};
            PluginHost fake;
            fake.rescan = fake.show_report = [] {};
            fake.folders.list = [&folders] { return folders; };
            fake.folders.add = [](const juce::File&) { throw Error(ErrorCode::conflict, "KJ already searches this folder"); };
            fake.folders.remove = [&folders](const juce::String& path) {
                std::erase_if(folders, [&](const auto& item) { return item.path == path; });
            };
            set_plugin_host(std::move(fake));
            dispatch(plugin_folders);
            require(settings_panel && settings_panel->current().getName() == "Plug-ins", "Plug-in Folders did not open its section");
            auto* folders_panel = &dynamic_cast<FolderSettings&>(settings_panel->current()).folders;
            require(!control<juce::Button>(*settings_panel, "Restore Defaults")->isVisible(), "The folder list offers defaults");
            require(control<juce::Button>(*folders_panel, "Remove " + folders[2].path) &&
                    !control<juce::Button>(*folders_panel, "Remove " + folders[0].path), "Only added folders can be removed");
            const bool was_dark = dark;
            for (const bool shade : {true, false}) {
                dark = shade;
                change_theme();
                require(image(*settings_panel,
                              run.getChildFile(shade ? "plugin-folders-dark.png" : "plugin-folders-light.png"), 2.0f),
                        "Cannot capture Plug-in Folders");
            }
            dark = was_dark;
            change_theme();
            const auto status_text = [folders_panel] { return control<juce::Component>(*folders_panel, "Plug-in folder status")->getDescription(); };
            require(status_text() == "2 folders need attention", "Folders with problems were not counted");
            folders_panel->add(run);
            require(status_text().contains("already"), "A refused folder gave no reason");
            const auto removed = folders[3].path;
            folders_panel->remove(removed);
            require(folders.size() == 4 && !control<juce::Button>(*folders_panel, "Remove " + removed) &&
                    status_text() == "1 folder needs attention", "Removing a folder did not update the list");
            settings_panel = nullptr;
            settings_window.reset();
            set_plugin_host(user);
        }
        {
            // #249: the folders of the sample library use the same list. The one of KJ cannot be changed or removed.
            using State = SearchedFolder::State;
            std::vector<SearchedFolder> folders{{"C:\\Users\\Musician\\AppData\\Roaming\\KJ\\Samples", {}, true, State::found, 24},
                {"D:\\Sounds\\Drums", "2 files could not be read", false, State::incomplete, 1812, {"Original/Amen.wav", "Original/Think.wav"}},
                {"E:\\Studio disk\\Loops", "Not found. It may be renamed, moved or on a disconnected drive", false, State::missing, 96}};
            int rescans{}, opened{};
            juce::String progress;
            SampleHost fake;
            fake.folders.list = [&folders] { return folders; };
            fake.folders.progress = [&progress] { return progress; };
            fake.folders.add = [&folders](const juce::File& folder) { folders.push_back({folder.getFullPathName(), {}, false, State::waiting, 0}); };
            fake.folders.remove = [&folders](const juce::String& path) {
                std::erase_if(folders, [&](const auto& item) { return item.path == path; });
            };
            fake.rescan = [&rescans] { ++rescans; };
            fake.open_own = [&opened] { ++opened; };
            set_sample_host(std::move(fake));
            dispatch(sample_folders);
            require(settings_panel && settings_panel->current().getName() == "Samples", "Sample Folders did not open its section");
            auto* panel = &dynamic_cast<FolderSettings&>(settings_panel->current()).folders;
            require(control<juce::Button>(*panel, "Remove " + folders[1].path) && !control<juce::Button>(*panel, "Remove " + folders[0].path),
                    "Only added sample folders can be removed");
            const bool was_dark = dark;
            for (const bool shade : {true, false}) {
                dark = shade;
                change_theme();
                require(image(*settings_panel, run.getChildFile(shade ? "sample-folders-dark.png" : "sample-folders-light.png"), 2.0f),
                        "Cannot capture Sample Folders");
            }
            dark = was_dark;
            change_theme();
            const auto status_text = [panel] { return control<juce::Component>(*panel, "Sample folder status")->getDescription(); };
            require(status_text() == "2 folders need attention", "A missing sample folder was not reported");
            folders[1] = {folders[1].path, {}, false, State::found, 1812};
            const auto removed = folders[2].path;
            panel->remove(removed);
            panel->add(run);
            require(folders.size() == 3 && !control<juce::Button>(*panel, "Remove " + removed) &&
                    control<juce::Button>(*panel, "Remove " + run.getFullPathName()), "The sample folder list did not follow its edits");
            panel->rescan();
            panel->extra();
            require(rescans == 1 && opened == 1, "Rescan or Open KJ Folder did nothing");
            progress = "Reading sounds: 12 new or changed";
            panel->sync();
            require(status_text() == progress && !control<juce::Button>(*panel, "Rescan")->isEnabled(), "The scan is not shown");
            settings_panel = nullptr;
            settings_window.reset();
            set_sample_host({});
        }
        {
            // #249: the Library tab over a real library, in folders of this run.
            const auto place = run.getChildFile("library");
            const auto kit = place.getChildFile("Kit");
            require(kit.createDirectory().wasOk(), "Cannot create the folder of the library check");
            const auto at = [](const juce::File& file) { return std::filesystem::path(file.getFullPathName().toWideCharPointer()); };
            const auto keep = [&](const char* sound_name, double hz) {
                std::vector<float> audio(22'050);
                for (std::size_t i = 0; i < audio.size(); ++i)
                    audio[i] = static_cast<float>(0.5 * std::sin(juce::MathConstants<double>::twoPi * hz * static_cast<double>(i) / 44'100) * std::exp(-static_cast<double>(i) / 8000));
                const auto bytes = AssetMedia::create(44'100, 1, audio)->encoded();
                require(kit.getChildFile(sound_name).replaceWithData(bytes.data(), bytes.size()), "Cannot write a sound");
                return sha256(bytes);
            };
            const auto low = keep("Deep hit.wav", 55), high = keep("Bright pluck.wav", 440);
            // Adding a sound to the project reads the application's library, so the check uses that one, moved here before
            // its first use. The user's own library must never be touched.
            const auto own = place.getChildFile("Own");
            const auto redirect = [](const char* name, const juce::File& to) {
#ifdef _WIN32
                return _wputenv_s(juce::String(name).toWideCharPointer(), to.getFullPathName().toWideCharPointer()) == 0;
#else
                return setenv(name, to.getFullPathName().toRawUTF8(), 1) == 0;
#endif
            };
            require(redirect("KJ_SAMPLES", own) && redirect("KJ_LIBRARY", place.getChildFile("Data")), "Cannot move the library");
            auto& library = application_sample_library();
            require(library.own_folder() == std::filesystem::weakly_canonical(at(own)), "The library was open before the check moved it");
            library.add_folder(at(kit));
            library.scan();
            library.analyze();
            library.set_tag(high, "kind", "loop");
            library.set_tag(high, "key", "Am");
            library.set_tag(high, "tempo", "92");
            SampleHost host;
            host.library = &library;
            set_sample_host(std::move(host));
            require(sounds && library_button.isVisible(), "The library has no tab");
            if (!show_library) dispatch(library_view);
            require(sounds->isVisible() && !show_assets && !show_patterns, "The Library tab did not open alone");
            sounds->refresh_now();
            require(sounds->shown().size() == 2 && sounds->shown()[1].id == low && sounds->shown()[1].tags.root &&
                    sounds->shown()[1].tags.root->value.note == 33, "The Library tab does not list the sounds with their tags");
            const bool was_dark = dark;
            for (const bool shade : {true, false}) {
                dark = shade;
                change_theme();
                require(image(*sounds, run.getChildFile(shade ? "library-dark.png" : "library-light.png"), 2.0f), "Cannot capture the Library tab");
            }
            dark = was_dark;
            change_theme();
            control<juce::Button>(*sounds, "Loop")->onClick();
            sounds->refresh_now();
            require(sounds->shown().size() == 1 && sounds->shown()[0].id == high, "The Loop lamp does not filter");
            require(!control<LampButton>(*sounds, "All")->getToggleState(), "All stays lit beside Loop");
            control<juce::Button>(*sounds, "All")->onClick();
            sounds->refresh_now();
            require(sounds->shown().size() == 2 && control<LampButton>(*sounds, "All")->getToggleState(), "All does not list every sound");
            // A sound without the tag is offered, not lost.
            library.set_tag(high, "kind", "none");
            control<juce::Button>(*sounds, "Loop")->onClick();
            sounds->refresh_now();
            auto* unsure = control<LampButton>(*sounds, "Show 1 more that is unsure");
            require(unsure && unsure->isVisible() && sounds->shown().empty(), "The Library tab hides that a sound was left out");
            require(image(*sounds, run.getChildFile("library-unsure.png"), 2.0f), "Cannot capture the unsure sounds");
            unsure->onClick();
            sounds->refresh_now();
            require(sounds->shown().size() == 1 && sounds->shown()[0].id == high && unsure->isVisible() && unsure->getName() == "Also 1 unsure",
                    "The lamp does not show the unsure sounds");
            unsure->onClick();
            control<juce::Button>(*sounds, "All")->onClick();
            sounds->refresh_now();
            require(!unsure->isVisible(), "The lamp stays without unsure sounds");
            library.set_tag(high, "kind", "loop");
            library.set_tag(low, "class", "kick");
            const auto classes = control<juce::ComboBox>(*sounds, "Class");
            for (int i = 0; i < classes->getNumItems(); ++i) if (classes->getItemText(i) == "Kick") classes->setSelectedItemIndex(i, juce::sendNotificationSync);
            sounds->refresh_now();
            require(sounds->shown().size() == 1 && sounds->shown()[0].id == low && sounds->shown()[0].tags.family->value == SoundFamily::percussive, "The class menu does not filter");
            classes->setSelectedId(1, juce::sendNotificationSync);
            const auto assets_before = state.view.project->assets.size(), tracks_before = state.view.project->tracks.size();
            const auto sound = library.find(low);
            const auto before = state.view.revision;
            add_library_sound(sound, true);
            require(state.view.revision == before + 1 && state.view.project->assets.size() == assets_before + 1 &&
                    state.view.project->tracks.size() == tracks_before + 1 && state.view.project->tracks.back().name == "Deep hit" &&
                    state.view.project->tracks.back().regions.size() == 1, "A library sound did not become a track in one step");
            dispatch(undo);
            require(state.view.project->assets.size() == assets_before && state.view.project->tracks.size() == tracks_before, "Undo kept a part of the library sound");
            dispatch(library_view);
            require(!sounds->isVisible(), "The Library tab did not close");
            set_sample_host({});
            require(!sounds && !library_button.isVisible(), "The tab outlived its library");
        }
        folder.getChildFile("workflow.txt").replaceWithText("PASS: GUI and text API snapshot, ID and history parity; MIDI editing and arrangement gestures; guarded save/reopen and WAV; 8192-note workspace paint; keyboard, pattern controls, linked editing, Make Unique, undo/redo, independent duplication and themed pattern captures, arrangement copy, cut and paste, snap toggle, automation points, track heights and folders, checkpoints and variants, settings window with staged audio choices and damaged settings files. Artifacts: " + run.getFileName());
        return true;
    } catch (const std::exception& e) {
        std::cerr << "Desktop workflow: " << e.what() << '\n';
        folder.getChildFile("workflow.txt").replaceWithText("FAIL: " + juce::String(e.what()));
        return false;
    }
}

int Workspace::verify_native(const juce::File& folder) {
    if (!folder.createDirectory().wasOk()) return 1;
    const auto log = folder.getChildFile("native-input.txt");
#ifdef _WIN32
    wchar_t desktop[128]{};
    if (!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME,
                                  desktop, sizeof desktop, nullptr) ||
        !std::wstring_view(desktop).starts_with(L"KJ-MIDI-")) {
        log.replaceWithText("BLOCKED: launch on the dedicated Windows test desktop.");
        return 2;
    }
    try {
        setBounds(30, 30, 1280, 800);
        addToDesktop(juce::ComponentPeer::windowAppearsOnTaskbar);
        setVisible(true);
        roll.audition = {};
        auto* peer = getPeer();
        require(peer != nullptr, "Could not create native peer");
        const auto window = static_cast<HWND>(peer->getNativeHandle());
        require(window && IsWindow(window), "Missing native window");
        const auto click = [&](juce::Point<int> point) {
            const auto scale = peer->getPlatformScaleFactor();
            const auto x = static_cast<int>(std::lround(point.x * scale));
            const auto y = static_cast<int>(std::lround(point.y * scale));
            const auto position = MAKELPARAM(x, y);
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, position);
            SendMessageW(window, WM_LBUTTONUP, 0, position);
        };
        dispatch(add_track);
        click(patterns_button.getBounds().getCentre());
        require(patterns.isVisible(), "Win32 click did not open the pattern library");
        click(patterns_button.getBounds().getCentre());
        require(!patterns.isVisible(), "Win32 click did not close the pattern library");
        const auto id = state.view.project->tracks.front().id;
        state.commit({AddClip{id, "Native empty clip", {0}, {bar}}});
        const auto lane = arrangement.getPosition().translated(header_width + 19, ruler_height + 12);
        require(getComponentAt(lane) == &arrangement, "Arrangement lane was covered");
        click(lane);
        require(state.selection.clip.value != 0, "Win32 click did not select the clip");
        const auto grid = roll.getPosition().translated(keyboard_width + 25, ruler_height + 22);
        require(getComponentAt(grid) == &roll, "Piano roll grid was covered");
        const auto base = state.view.revision;
        click(grid);
        require(state.view.revision == base + 1 &&
                locate(*state.view.project, state.selection.clip).source->notes.size() == 1,
                "Win32 down/up did not place a note in the selected clip");
        click(grid.translated(96, 25));
        require(locate(*state.view.project, state.selection.clip).source->notes.size() == 2,
                "Win32 dispatch did not place a second note");
        const auto selected_clip = state.selection.clip;
        const auto project_before_switch = state.view.project;
        click(mixing.getBounds().getCentre());
        require(mixer.isVisible() && !roll.isVisible(), "Win32 mixer tab failed");
        click(production_button.getBounds().getCentre());
        require(roll.isVisible() && state.view.project == project_before_switch && state.selection.clip == selected_clip,
                "Win32 workspace switch lost selection");
        click(instruments_button.getBounds().getCentre());
        require(instruments.list.isVisible() && instruments.getNumRows() == 1, "Instrument browser failed");
        click(instruments_button.getBounds().getCentre());
        const auto bundled = fixture_file("after-hours/after-hours.kj");
        require(load(bundled, true), "Cannot load native asset fixture");
        click(assets_button.getBounds().getCentre());
        require(assets.isVisible(), "Win32 click did not open the asset library");
        auto* list = control<juce::ListBox>(assets, "Project audio assets");
        require(list && list->getListBoxModel()->getNumRows() == 4, "The native asset library did not expose its rows");
        click(getLocalPoint(list, list->getRowPosition(1, true).getCentre()));
        require(list->getSelectedRow() == 1, "Win32 click did not select a sample");
        auto* audition = control<juce::TextButton>(assets, "Audition");
        require(audition && audition->isEnabled(), "The native selection did not enable sample audition");
        click(assets_button.getBounds().getCentre());
        require(!assets.isVisible(), "Win32 click did not close the asset library");
        require(load(fixture_file("yard-signal/yard-signal.kj"), true), "Cannot load native Channel Rack fixture");
        show_channel_rack();
        const auto* lane_model = rack.selected_lane();
        require(lane_model != nullptr, "The native rack did not select a lane");
        const auto source_id = lane_model->source;
        const auto count = find_source(*state.view.project, source_id)->notes.size();
        const auto cell = getLocalPoint(&rack, juce::Point<int>{rack.step_x(1) + 10, rack.row_y(0) + 12});
        require(getComponentAt(cell) == &rack, "The native step grid was covered");
        click(cell);
        require(find_source(*state.view.project, source_id)->notes.size() == count + 1,
                "Win32 mouse messages did not create a canonical rack note");
        auto extended = *state.view.project;
        const auto initial_placements = extended.pattern_placements;
        for (int repeat = 1; repeat < 35; ++repeat) {
            for (auto placement : initial_placements) {
                placement.id = PatternPlacementId{extended.next_id++};
                placement.start.value += repeat * 12 * bar;
                extended.pattern_placements.push_back(placement);
            }
        }
        state.replace(std::move(extended));
        const auto output = folder.getChildFile("native-cancel.wav");
        const auto path = std::filesystem::path(output.getFullPathName().toWideCharPointer());
        save_wave(path, {48'000, {}, {244, -123}, true});
        juce::MemoryBlock before, after;
        require(output.loadFileAsData(before), "Cannot read the existing test output");
        const auto snapshot = state.view.project;
        start_wave_export(select_wave_destination(path), true, true);
        for (int attempt = 0; attempt < 200 && active_export->completed.load() < 500'000; ++attempt)
            juce::Thread::sleep(5);
        update_export_progress();
        require(export_progress.isVisible() && export_fraction > 0 && export_fraction < 1,
                "The export did not show real block progress");
        setSize(850, 600);
        require(image(*this, folder.getChildFile("export-progress.png"), 1), "Could not capture export progress");
        require(getComponentAt(export_cancel.getBounds().getCentre()) == &export_cancel,
                "The native cancel button was covered");
        const auto cancel_started = std::chrono::steady_clock::now();
        click(export_cancel.getBounds().getCentre());
        require(!export_cancel.isEnabled(), "Win32 click did not cancel the export");
        export_job.join();
        const auto cancel_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - cancel_started).count();
        require(state.view.project == snapshot && !state.dirty() && !transport.running(),
                "Cancelling export changed musical state or started playback");
        require(output.loadFileAsData(after) && before == after, "Cancelled export replaced the existing WAV");
        const auto dpi = GetDpiForWindow(window);
        removeFromDesktop();
        log.replaceWithText("PASS: Win32 mouse messages through the JUCE peer toggled Patterns and Assets, selected a sample, edited the piano roll and toggled a canonical rack step at DPI "
                           + juce::String(dpi) + ". Dedicated desktop, no physical pointer movement.\n"
                           "PASS: rendered-frame progress and native Cancel during overwrite. Worker stopped after " +
                           juce::String(cancel_ms, 2) + " ms. Prior WAV and project preserved.");
        return 0;
    } catch (const std::exception& e) {
        if (getPeer()) removeFromDesktop();
        log.replaceWithText("FAIL: " + juce::String(e.what()));
        return 1;
    }
#else
    log.replaceWithText("BLOCKED: native input harness is Windows-only.");
    return 2;
#endif
}

// #254: real keys, held together, reach the instrument as Windows reports them. It types on the desktop of the user, so
// it runs only in CI, and every key is sent only while the window of the test is in front.
int Workspace::verify_held_keys(const juce::File& folder) {
    if (!folder.createDirectory().wasOk()) return 1;
    const auto log = folder.getChildFile("held-keys.txt");
#ifdef _WIN32
    if (juce::SystemStats::getEnvironmentVariable("CI", {}).isEmpty()) {
        log.replaceWithText("BLOCKED: this check types on the desktop, so it runs only in CI.");
        return 2;
    }
    std::vector<WORD> down;
    const auto put = [](WORD key, bool press) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = key;
        input.ki.wScan = static_cast<WORD>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC));
        input.ki.dwFlags = (press ? 0u : static_cast<DWORD>(KEYEVENTF_KEYUP)) | (key == VK_DELETE ? static_cast<DWORD>(KEYEVENTF_EXTENDEDKEY) : 0u);
        require(SendInput(1, &input, sizeof input) == 1, "Windows took no key");
    };
    const auto pump = [](int milliseconds) {
        const auto end = GetTickCount64() + static_cast<ULONGLONG>(milliseconds);
        do {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            juce::Thread::sleep(5);
        } while (GetTickCount64() < end);
    };
    try {
        state.commit({AddTrack{"Lead"}});
        const auto track = state.view.project->tracks.front().id;
        state.commit({AssignInstrument{track, "kj.wave-synth"}, AddClip{track, "Part", {}, {bar}}});
        setBounds(30, 30, 1280, 800);
        addToDesktop(juce::ComponentPeer::windowAppearsOnTaskbar);
        setVisible(true);
        const auto window = static_cast<HWND>(getPeer()->getNativeHandle());
        // The last input belongs to this process, so Windows lets it come to the front.
        put(VK_F15, true);
        put(VK_F15, false);
        SetForegroundWindow(window);
        pump(300);
        const auto front = [&] { require(GetForegroundWindow() == window, "The window of the test is not in front"); };
        const auto press = [&](WORD key) { front(); put(key, true); down.push_back(key); pump(60); };
        const auto lift = [&](WORD key) { put(key, false); std::erase(down, key); pump(60); };

        std::vector<unsigned> heard, ended;
        roll.live_key = [&](unsigned pitch, unsigned velocity) { (velocity ? heard : ended).push_back(pitch); };
        state.selection.choose(track, {}, false);
        state.publish();
        arrangement.grabKeyboardFocus();
        roll.typing_keyboard = true;
        for (const auto& chord : {std::vector<WORD>{'Z', 'C', 'B'}, std::vector<WORD>{'Q', 'E', 'T'}, std::vector<WORD>{'Z', 'X', 'C', 'V', 'B', 'N'}}) {
            heard.clear();
            ended.clear();
            for (const auto key : chord) press(key);
            pump(700); // Longer than the delay of the automatic repeat.
            require(heard.size() == chord.size() && ended.empty(), "Keys that are held together do not all sound");
            lift(chord[1]);
            require(ended == std::vector{heard[1]}, "Letting one key go did not end only its note");
            for (const auto key : {chord.front(), chord.back()}) lift(key);
            for (const auto key : chord) if (std::ranges::find(down, key) != down.end()) lift(key);
            require(ended.size() == heard.size(), "A note hangs");
        }

        // Delete and F2 have codes that a 16-bit character cuts down to "." and Q.
        heard.clear();
        state.selection.choose(track, state.view.project->tracks.front().clips.front().id, false);
        state.publish();
        arrangement.grabKeyboardFocus();
        press(VK_DELETE);
        lift(VK_DELETE);
        require(heard.empty() && state.view.project->tracks.front().clips.empty(), "Delete played a note instead of deleting the item");
        for (const WORD key : {VK_F2, VK_F3, VK_F5}) { press(key); lift(key); }
        require(heard.empty(), "A function key played a note");
        removeFromDesktop();
        log.replaceWithText("PASS: chords of three and six real keys, one key let go, Delete and function keys with the instrument mode on.");
        return 0;
    } catch (const std::exception& e) {
        for (const auto key : down) {
            INPUT input{};
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = key;
            input.ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(1, &input, sizeof input);
        }
        if (getPeer()) removeFromDesktop();
        log.replaceWithText("FAIL: " + juce::String(e.what()));
        std::cerr << e.what() << '\n';
        return 1;
    }
#else
    log.replaceWithText("BLOCKED: real keys are sent only on Windows.");
    return 2;
#endif
}

int Workspace::verify_long_export_device(const juce::File& fixture, const juce::File& folder) {
    if (!folder.createDirectory().wasOk()) return 1;
    const auto report = folder.getChildFile("long-export-device.txt");
    try {
        require(load(fixture, true), "Cannot open the disposable long-form project");
        require(playback_extent(*state.view.project).value > 1'000'000, "Expected the long-form fixture");
        if (!transport.open()) {
            report.replaceWithText("BLOCKED: " + transport.error());
            return 2;
        }
        using namespace std::chrono_literals;
        const auto initial = state.view;
        const auto output = folder.getChildFile("desktop-long.wav");
        require(!output.exists(), "Use a fresh device evidence directory");
        require(transport.control({TransportAction::play}, initial.project) == TransportError::none, "Long arrangement playback failed");
        export_to(output);
        for (int step = 0; step < 12; ++step) {
            if (step == 3) {
                const auto& lane = initial.project->patterns.front().lanes.back();
                const auto& note = find_source(*initial.project, lane.source)->notes.front();
                auto changed = note.data;
                --changed.pitch;
                state.commit({EditNote{note.id, changed}});
                transport.seek({30'690});
            }
            if (step == 5)
                require(transport.loop_pattern(initial.project->patterns.front().id, state.view.project) ==
                        TransportError::none, "Pattern loop failed during export");
            if (step == 9) {
                transport.stop();
                require(transport.control({TransportAction::play}, state.view.project) == TransportError::none,
                        "Could not return from pattern loop to long arrangement");
                transport.seek({playback_extent(*initial.project).value - bar});
            }
            state.commit({SetMasterGain{-370 + step * 25},
                SetTrackPan{initial.project->tracks.front().id, -500 + step * 70}});
            transport.update(state.view.project);
            transport.collect();
            juce::Thread::sleep(25);
        }
        require(transport.observed_signal() && transport.running(), "The real callback lost output or transport");
        require(state.view.revision > initial.revision && active_export->completed.load() > 0,
                "Edits and file processing did not overlap");
        export_job.join();
        require(output.getSize() > 100'000'000, "The desktop did not publish the long WAV");
        const auto device = transport.device_status();
        transport.stop();
        report.replaceWithText("PASS: long playback with live note and mixer edits, seek, pattern looping and immutable WAV export.\n" +
            juce::String(device.rate) + " Hz, " + juce::String(device.block) + " frames, " + juce::String(device.outputs) +
            " channels. " + transport.profile());
        return 0;
    } catch (const std::exception& e) {
        report.replaceWithText("FAIL: " + juce::String(e.what()));
        return 1;
    }
}

int Workspace::verify_production_device(const juce::File& folder) {
    using namespace std::chrono_literals;
    if (!folder.createDirectory().wasOk()) return 1;
    const auto report = folder.getChildFile("production-device.txt");
    juce::String evidence;
    try {
        for (const auto tracks : {1u, 8u, 16u}) {
            Transport output(state.devices, true);
            if (!output.open()) {
                report.replaceWithText(evidence + "BLOCKED: " + output.error());
                return 2;
            }
            Project fixture{"Production Device Probe", 120'000, 1, {}};
            MidiSource source{{1}, "Sustained tones", {61'440}, {}};
            fixture.next_source_id = 2;
            for (const auto pitch : {45u, 52u, 57u, 60u})
                source.notes.push_back({{fixture.next_id++}, {{}, source.length, pitch, 91}});
            fixture.sources.push_back(source);
            const auto first_track = TrackId{fixture.next_id};
            for (unsigned i = 0; i < tracks; ++i) {
                Track track{{fixture.next_id++}, "Synth " + std::to_string(i + 1), {}};
                track.clips.push_back({{fixture.next_id++}, "Linked tones", {}, source.length, source.id});
                track.instrument = {"kj.poly-synth", 1, {{"attack", std::int32_t{10}}, {"decay", std::int32_t{160}},
                    {"level", std::int32_t{120}}, {"release", std::int32_t{175}}, {"sustain", std::int32_t{720}},
                    {"waveform", static_cast<std::int32_t>(i % 4)}}};
                track.mix = {-900, static_cast<int>(i % 7) * 200 - 600, false, false};
                fixture.tracks.push_back(std::move(track));
            }
            fixture.master_gain = -600;
            Session session(std::move(fixture), state.devices);
            const auto initial = session.snapshot();
            require(output.control({TransportAction::play}, initial.project) == TransportError::none, "Cannot start production playback");
            const auto device = output.device_status();
            AudioJobs jobs(state.devices);
            if (tracks == 16)
                jobs.submit_render("probe", "overlap", {initial.project, "probe", initial.revision, {}},
                    {192'000, TickRange{{}, {4320}}, true});
            const auto begin = std::chrono::steady_clock::now();
            const auto duration = tracks == 16 ? 2400ms : 900ms;
            auto snapshot = initial;
            int step = 0;
            const auto edit = [&](std::span<const Command> batch) {
                snapshot = session.commit(snapshot.revision, batch).state;
                output.update(snapshot.project);
            };
            while (std::chrono::steady_clock::now() - begin < duration) {
                const std::array<Command, 3> changes{SetTrackGain{first_track, -1200 + (step % 8) * 100},
                    SetTrackPan{first_track, -1000 + (step % 11) * 200},
                    SetTrackMute{first_track, step % 9 == 4}};
                edit(changes);
                if (step == 10) {
                    const std::array<Command, 3> structural{SetTrackSolo{first_track, true},
                        SetDeviceParameter{first_track, "waveform", std::int32_t{2}}, SetTempo{126'000}};
                    edit(structural);
                    output.seek({7680});
                }
                if (step == 14) {
                    const std::array<Command, 1> clear{SetTrackSolo{first_track, false}};
                    edit(clear);
                }
                ++step;
                juce::Thread::sleep(24);
            }
            require(output.observed_signal() && output.running(), "Production playback did not keep running");
            if (tracks == 16) {
                using enum AudioJobState;
                const auto deadline = AudioJobs::Clock::now() + 8s;
                while (AudioJobs::Clock::now() < deadline) {
                    const auto job_state = jobs.status("probe", "overlap", AudioJobKind::render).state;
                    if (job_state != queued && job_state != running) break;
                    juce::Thread::sleep(10);
                }
                require(jobs.status("probe", "overlap", AudioJobKind::render).state == completed,
                        "Concurrent production render did not complete");
            }
            evidence += juce::String(tracks) + " tracks, " + juce::String(tracks * 4) + " voices, " +
                juce::String(device.rate) + " Hz, " + juce::String(device.block) + " frames, " +
                juce::String(device.outputs) + " channels. Deadline " +
                juce::String(1e6 * device.block / device.rate, 1) + " us. Edit window " +
                juce::String(static_cast<juce::int64>(duration.count())) + " ms. " + output.profile() + "\n";
            output.manager.closeAudioDevice();
            require(output.device_status().rate == 0, "Closed device retained its sample rate");
            output.manager.restartLastAudioDevice();
            require(output.control({TransportAction::play}, snapshot.project) == TransportError::none,
                    "Device restart did not resume the prepared project");
            output.stop();
        }
        report.replaceWithText("PASS: dense playback, gain/pan/mute/solo, waveform/tempo, seek, offline coexistence, and restart.\n" +
            evidence + "NOT RUN: endurance, audible transitions, OS jitter, hardware underruns, memory residency, cross-endpoint stress.");
        return 0;
    } catch (const std::exception& e) {
        report.replaceWithText("FAIL: " + juce::String(e.what()) + "\n" + evidence);
        return 1;
    }
}

int Workspace::verify_device(const juce::File& folder) {
    if (!folder.createDirectory().wasOk()) return 1;
    auto log = folder.getChildFile("device.txt");
    Transport output(state.devices, true);
    if (!output.open()) {
        log.replaceWithText("BLOCKED: " + output.error());
        return 2;
    }
    const Note tone{{3}, {{0}, {7680}, 69, 100}};
    const MidiClip clip{{2}, "Reference", {0}, {7680}, {1}};
    const Track track{{1}, "Instrument", {clip}};
    auto project = std::make_shared<const Project>(
        Project{"Audio smoke", 120'000, 4, {track}, {{{1}, "Reference", {7680}, {tone}}}, 2});
    const auto wait = [](const auto& predicate) {
        for (int attempt = 0; attempt < 200; ++attempt) {
            if (predicate()) return true;
            juce::Thread::sleep(10);
        }
        return false;
    };
    try {
        require(output.audition(69, 100), "Device did not accept a piano preview");
        require(wait([&] { return output.observed_audition(); }) &&
                !output.running() && output.position().value == 0,
                "Piano preview did not synthesize independently of transport");
        output.toggle(project);
        require(wait([&] { return output.observed_signal() && output.position().value > 70; }),
                "Device callback did not advance and synthesize signal");
        Session edits(*project, state.devices);
        const auto initial_peak = output.observed_playback_peak();
        require(initial_peak > 0.01f, "Reference signal peak was too low");
        auto reduced = tone.data;
        reduced.velocity = 25;
        const std::array<Command, 1> soften{EditNote{tone.id, reduced}};
        output.update(edits.commit(0, soften).state.project);
        require(wait([&] {
            const auto peak = output.observed_playback_peak();
            return peak > initial_peak * 0.20f && peak < initial_peak * 0.30f;
        }), "Live velocity edit did not change callback level");
        const std::array<Command, 1> remove{RemoveNote{tone.id}};
        output.update(edits.commit(1, remove).state.project);
        require(wait([&] { return output.observed_playback_peak() == 0; }),
                "Removed note remained active in playback");
        const std::array<Command, 1> add{AddNote{clip.id, tone.data}};
        output.update(edits.commit(2, add).state.project);
        require(wait([&] { return output.observed_playback_peak() > initial_peak * 0.9f; }),
                "Added note did not enter active playback");
        output.seek({1920});
        require(wait([&] { return output.position().value > 1970; }), "Device seek did not resume from requested tick");
        output.toggle(project);
        require(!output.running(), "Pause did not stop the transport");
        const auto paused = output.position();
        juce::Thread::sleep(50);
        require(!output.running() && paused == output.position(), "Paused playhead advanced");
        auto changed = std::make_shared<Project>(*project);
        changed->tempos.front().milli_bpm = 145'000;
        output.update(changed);
        output.toggle(changed);
        require(wait([&] { return output.position().value > paused.value + 60; }),
                "Playback did not resume after plan replacement");
        output.stop();
        require(!output.running() && output.position().value == 0, "Stop did not reset to project start");
        log.replaceWithText("PASS: " + output.device_text() +
            ". Hardware callback synthesized non-zero samples for piano audition and playback before muting output. Live velocity, note deletion and insertion, seek, pause, plan replacement and stop verified.");
        return 0;
    } catch (const std::exception& e) {
        log.replaceWithText("FAIL: " + juce::String(e.what()));
        return 1;
    }
}

#ifdef KJ_ENABLE_LIVE_VERIFICATION
void Workspace::verify_timeline_ui(const juce::File& folder, std::function<void(bool)> done, int step) {
    try {
        if (step == 0) {
            const auto run = folder.getChildFile("run-" + juce::Uuid().toString());
            require(run.createDirectory().wasOk(), "Cannot create timeline verification directory");
            const auto fixture = fixture_file("live-session.kj");
            setSize(1280, 800);
            require(load(fixture, true), "Cannot load timeline verification project");
            dispatch(add_track);
            require(!conductor_button.isVisible(), "The Conductor button should be replaced by the ruler menu");
            dispatch(conductor_view);
            require(arrangement.conductor && conductor_button.getToggleState(), "Tempo and meter lanes did not open");
            effective_tempo.showEditor();
            effective_tempo.getCurrentTextEditor()->setText("112.500", false);
            effective_tempo.hideEditor(false);
            verify_timeline_ui(run, std::move(done), 1);
            return;
        }
        if (step <= 4) {
            constexpr std::array ticks{1920, 5760, 3840, 5760};
            const auto start = ticks[static_cast<std::size_t>(step - 1)];
            const auto x = header_width + static_cast<int>(std::lround(arrangement.timeline.x(start)));
            arrangement.mouseDown(mouse(arrangement, {x, ruler_height + (step == 3 ? 26 : 4)}, 2));
            auto* form = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
            require(form != nullptr, "Timeline double click did not open exact editor");
            const auto set = [&](const char* field, const char* value) {
                auto* editor = form->getTextEditor(field);
                require(editor != nullptr, "Missing timing editor field");
                editor->setText(value, false);
            };
            if (step == 1) set("bpm", "156.250");
            if (step == 2) set("bpm", "98.000");
            if (step == 3) { set("numerator", "6"); set("denominator", "8"); }
            if (step == 4) { set("tick", "6000"); set("bpm", "101.000"); }
            form->exitModalState(1);
            juce::MessageManager::callAsync([this, folder, done = std::move(done), step] {
                verify_timeline_ui(folder, done, step + 1);
            });
            return;
        }
        const auto snapshot = state.view.project;
        require(snapshot->initial_tempo() == 112'500 && snapshot->tempos.size() == 3 &&
                snapshot->meters.size() == 2 && snapshot->tempos.back() == TempoPoint{{4}, {6000}, 101'000},
                "Conductor edits did not publish the exact map");
        dispatch(undo);
        require(state.view.project->tempos.back().start == Tick{5760}, "Undo did not reverse timing point movement");
        dispatch(redo);
        require(*state.view.project == *snapshot, "Redo did not restore the timing map");
        snap.setSelectedId(4, juce::dontSendNotification);
        snap.onChange();
        require(arrangement.snapped(5280) == 6720, "Arrangement bar snap did not follow 6/8");
        transport.seek({1920});
        timerCallback();
        require(arrangement.keyPressed(juce::KeyPress(juce::KeyPress::rightKey, juce::ModifierKeys::altModifier, 0)) &&
                transport.position() == Tick{3840}, "Bar navigation did not land on the meter change");
        require(position.getText() == "2.1.1" && meter.getText() == "6/8" &&
                effective_tempo.getText() == "156.250 BPM" && elapsed.getText() == "0:01.834",
                "Transport is inconsistent with the timeline indexes");
        static_cast<juce::Component&>(effective_tempo).mouseDoubleClick(mouse(effective_tempo, {12, 10}, 2));
        require(effective_tempo.isBeingEdited(), "Double-click did not open the BPM editor");
        effective_tempo.getCurrentTextEditor()->setText("135,5", false);
        timerCallback();
        effective_tempo.hideEditor(false);
        require(state.view.project->tempos[1].milli_bpm == 135500 && state.view.project->initial_tempo() == 112500,
                "Inline BPM changed the wrong tempo point");
        dispatch(undo);
        effective_tempo.showEditor();
        effective_tempo.getCurrentTextEditor()->setText("90", false);
        effective_tempo.hideEditor(true);
        require(*state.view.project == *snapshot, "Cancelled tempo edit mutated the map");
        timerCallback();
        dark = false;
        change_theme();
        require(image(*this, folder.getChildFile("timeline-light.png"), 1), "Timeline light capture failed");
        dark = true;
        change_theme();
        setSize(850, 600);
        require(image(*this, folder.getChildFile("timeline-dark-200pct.png"), 2), "Timeline dark capture failed");
        const auto file = folder.getChildFile("timeline-gui.kj");
        state.save(file.getFullPathName().toWideCharPointer());
        require(load(file) && *state.view.project == *snapshot, "Timeline project changed after reopen");
        folder.getChildFile("workflow.txt").replaceWithText("PASS: tempo and meter exact editors, keyboard bar navigation, transport, snap, history and save/reopen.");
        done(true);
    } catch (const std::exception& e) {
        std::cerr << "Timeline workspace: " << e.what() << '\n';
        folder.getChildFile("workflow.txt").replaceWithText("FAIL: " + juce::String(e.what()));
        done(false);
    }
}

int Workspace::verify_live(const juce::File& folder, const juce::String& mode) {
    using namespace std::chrono_literals;
    const auto report_file = folder.getChildFile("desktop-live.txt");
    try {
        require(folder.isDirectory(), "Missing isolated live verification directory");
        const auto fixture = folder.getChildFile("fixture.kj");
        const auto saved = folder.getChildFile("saved.kj");
        const Note tone{{3}, {{0}, {7680}, 69, 100}};
        require(!fixture.exists() && !saved.exists(), "Use a fresh isolated live verification directory");
        const auto production = mode == "--verify-production-live";
        const auto history_workflow = mode == "--verify-history-live";
        const auto asset_workflow = history_workflow || mode == "--verify-assets-live";
        const auto rack_workflow = mode == "--verify-rack-live";
        const auto import_workflow = mode == "--verify-import-live";
        const auto files_workflow = mode == "--verify-files-live";
        const auto bundled = fixture_file(asset_workflow || rack_workflow ? "after-hours/after-hours.kj" :
                                          production ? "copper-coast.kj" : "live-session.kj");
        require(bundled.copyFileTo(fixture), "Cannot copy the bundled live fixture");
        if (asset_workflow || rack_workflow)
            require(bundled.getSiblingFile("after-hours.kj.kj-assets").copyDirectoryTo(folder.getChildFile("fixture.kj.kj-assets")),
                    "Cannot copy the bundled audio objects");
        setSize(1280, 800);
        require(load(fixture, true), "Cannot load the isolated live fixture");
        if (mode == "--verify-patterns") state.replace(Project{"Pattern Parity", 120'000, 1, {}});
        else if (import_workflow) state.replace(Project{"Import Verification", 120'000, 1, {}});
        else if (!production && !asset_workflow && !rack_workflow) dispatch(add_track); // Deliberately unsaved workspace edit.
        const auto agent = mode == "--verify-mcp-agent";
        const auto initial = state.view.project;
        const ClipId selected{agent ? 4u : 2u};
        state.selection.choose({1}, selected, false);
        state.selection.piano = true;
        state.publish();
        dispatch(live_enable);
        require(live.enabled(), "Could not enable the isolated endpoint");
        require(folder.getChildFile("ready").create().wasOk(), "Cannot announce the test endpoint");
        const auto wait = [&](const auto& predicate, std::chrono::milliseconds timeout) {
            const auto deadline = std::chrono::steady_clock::now() + timeout;
            while (std::chrono::steady_clock::now() < deadline) {
#ifdef _WIN32
                // A WAV export or a render to audio reports its end through the message queue, which this loop has to serve itself.
                if (files_workflow || asset_workflow) {
                    MSG event{};
                    while (PeekMessageW(&event, nullptr, 0, 0, PM_REMOVE)) {
                        TranslateMessage(&event);
                        DispatchMessageW(&event);
                    }
                }
#endif
                timerCallback();
                if (predicate()) return true;
                juce::Thread::sleep(10);
            }
            return false;
        };
        if (agent) {
            bool approved = false;
            require(wait([&] {
                if (!approved) {
                    if (const auto pending = live.pending(); pending && pending->label == "KJ MCP adapter") {
                        live.decide(pending->ticket, true, true);
                        approved = true;
                    }
                }
                return folder.getChildFile("agent.done").existsAsFile();
            }, 180s), "The isolated agent run did not complete");
            stop_live();
            require(approved, "The agent did not request access through MCP");
            const auto* source = locate(*state.view.project, selected).source;
            require(source && *source == *locate(*initial, selected).source, "The agent altered the original chord");
            bool variant = false;
            for (const auto& track : state.view.project->tracks)
                for (const auto& clip : track.clips) {
                    const auto& notes = source_of(*state.view.project, clip).notes;
                    if (clip.id.value >= initial->next_id && !notes.empty()) {
                        variant = true;
                        for (const auto& note : notes)
                            require(std::ranges::any_of(source->notes, [&](const Note& original) {
                                return original.data.pitch == note.data.pitch;
                            }), "The variation used a pitch absent from the source harmony");
                    }
                }
            require(variant && state.dirty() && state.history_available(false), "No editable variation was committed");
            state.save(saved.getFullPathName().toWideCharPointer());
            report_file.replaceWithText("PASS: external agent created an editable variation using source pitches. "
                                        "Original chord unchanged, shared revision and history advanced.");
            return 0;
        }
        const auto checkpoint = [&](const char* name, const auto& action) {
            require(wait([&] { return folder.getChildFile(juce::String(name) + ".request").existsAsFile(); }, 20s), name);
            action();
            require(folder.getChildFile(juce::String(name) + ".done").create().wasOk(), "Cannot acknowledge desktop step");
        };
        const auto approve = [&](bool write) {
            const auto pending = live.pending();
            require(pending.has_value(), "Expected an IPC pairing request");
            live.decide(pending->ticket, true, write);
        };
        if (import_workflow) {
            checkpoint("pair-no-import", [&] { approve(false); });
            checkpoint("pair-import", [&] { approve(false); });
            checkpoint("deny-import", [&] {
                require(wait([&] { return live.pending_import().has_value(); }, 10s), "Expected pending import to deny");
                const auto req = live.pending_import();
                require(req && req->files.size() == 1 && req->files[0].format == "WAV" && req->bytes() > 44 && !req->files[0].path.empty(),
                        "Invalid import metadata");
                live.decide_import(req->id, false);
            });
            checkpoint("timeout-import", [&] {
                require(wait([&] { return live.pending_import().has_value(); }, 10s), "Expected pending import to time out");
                live.advance_grant_clock(LiveSession::approval_window + 1min);
                live.tick();
                require(!live.pending_import().has_value(), "Pending import did not expire");
            });
            checkpoint("allow-import", [&] {
                require(wait([&] { return live.pending_import().has_value(); }, 10s), "Expected pending import to allow");
                const auto req = live.pending_import();
                require(req && req->files.size() == 1 && req->files[0].format == "WAV" && req->bytes() > 44 && !req->files[0].path.empty(),
                        "Invalid import metadata");
                live.decide_import(req->id, true);
            });
            for (const std::string_view name : {"deny-files", "corrupt-files", "allow-files"})
                checkpoint(name.data(), [&] {
                    require(wait([&] { return live.pending_import().has_value(); }, 10s), "Expected a pending import of several files");
                    const auto req = live.pending_import();
                    require(req && req->files.size() == 12 && req->files.back().name == "Kit 11" &&
                            req->bytes() > 11 * req->files.front().bytes, "Invalid metadata for several files");
                    live.decide_import(req->id, name != "deny-files");
                    require(!live.pending_import().has_value(), "One answer did not cover every file");
                });
            // ADR-069: Allow All on a connection grants every permission and stops the confirmations.
            checkpoint("allow-all-connection", [&] {
                require(live.pending().has_value(), "Expected a pending connection to allow for the session");
                live.allow_all(live.pending()->ticket);
                require(live.status().contains("Allow All"), "The status hides Allow All");
            });
            checkpoint("save-reopen", [&] {
                state.save(saved.getFullPathName().toWideCharPointer());
                state.replace(Project{"Cleared", 120'000, 1, {}});
                require(load(saved) && state.view.project->assets.size() == 1 &&
                        state.view.project->assets.front().availability() == AssetAvailability::available,
                        "Imported asset did not survive save and reopen");
            });
            checkpoint("done", [&] { stop_live(); });
            report_file.replaceWithText("PASS: scoped audio import, confirmation deny/timeout/allow, Sampler render, undo/redo, save/reopen.");
            return 0;
        }
        if (files_workflow) {
            // API-004-EXPORT (ADR-051): the proposals land in an isolated folder instead of the user's documents.
            const auto outputs = folder.getChildFile("outputs");
            require(outputs.createDirectory().wasOk(), "Cannot create the isolated output folder");
            const std::filesystem::path root(outputs.getFullPathName().toWideCharPointer());
            live.file_actions.projects_folder = [root] { return root; };
            const auto own = root / "Glass"; // ADR-094: the folder that a project gets with its first file.
            const auto request = [&](bool exporting, const wchar_t* name, const std::filesystem::path& parent, bool fresh = false) {
                require(wait([&] { return live.pending_file().has_value(); }, 10s), "Expected a pending save or export");
                const auto pending = *live.pending_file();
                require((pending.kind != LiveSession::FileRequest::Kind::save) == exporting && pending.path.filename() == name &&
                            pending.path.parent_path() == parent && pending.new_folder == fresh &&
                            std::filesystem::exists(parent) != fresh && pending.content.empty() != exporting,
                        "Unexpected destination or content in the confirmation");
                return pending.id;
            };
            checkpoint("pair-reader", [&] { approve(false); });
            checkpoint("pair-files", [&] { approve(false); });
            checkpoint("deny-save", [&] { live.decide_file(request(false, L"Glass.kj", own, true), false); });
            checkpoint("timeout-save", [&] {
                request(false, L"Glass.kj", own, true);
                live.advance_grant_clock(LiveSession::approval_window + 1min);
                live.tick();
                require(!live.pending_file(), "The pending save did not expire");
            });
            checkpoint("conflict-save", [&] {
                const auto id = request(false, L"Glass.kj", own, true);
                state.commit({RenameTrack{state.view.project->tracks.front().id, "Renamed"}});
                bool refused = false;
                try { live.decide_file(id, true); } catch (const Error& error) { refused = error.code == ErrorCode::conflict; }
                require(refused && state.path.empty() && !std::filesystem::exists(own), "A save replaced the revision that the client observed");
            });
            checkpoint("allow-save", [&] {
                live.decide_file(request(false, L"Glass.kj", own, true), true);
                require(state.path.filename() == "Glass.kj" && !state.dirty(), "Save As did not attach the new file");
            });
            checkpoint("choose-save", [&] {
                // The musician picked another location in the native dialog.
                live.decide_file(request(false, L"Glass 2.kj", own), true, root / "Chosen.kj");
                require(state.path.filename() == "Chosen.kj", "The chosen location was not used");
            });
            checkpoint("deny-export", [&] { live.decide_file(request(true, L"Drop A.wav", root), false); });
            // #245: a plug-in window with changes that the project does not hold. The export asks what to do with them.
            const auto real_editors = state.pending_editors;
            const auto real_apply = state.apply_editors;
            const auto open_editor = [&] {
                const auto& first = state.view.project->tracks.front();
                state.pending_editors = [record = EditorRecord{first.id.value, 0, first.instrument.type, EditorPhase::open, true}] {
                    return std::vector{record};
                };
            };
            checkpoint("allow-export", [&] {
                live.decide_file(request(true, L"Drop A.wav", root), true);
                open_editor();
            });
            checkpoint("allow-second", [&] {
                const auto id = request(true, L"Drop A 2.wav", root);
                require(live.pending_file()->editors.size() == 1, "The export did not mention the open plug-in window");
                const auto prior = state.view.revision;
                live.decide_file(id, true);
                require(state.view.revision == prior, "Exporting without the changes applied them");
                state.pending_editors = real_editors;
                require(wait([&] { return !export_busy; }, 20s), "The second export did not finish");
            });
            // ADR-074: one answer covers every file of a track export, in a folder that must not exist.
            checkpoint("allow-tracks", [&] {
                require(live.pending_file() || wait([&] { return live.pending_file().has_value(); }, 10s), "Expected a track export");
                require(live.pending_file()->files >= 2, "The confirmation hides how many files it covers");
                live.decide_file(request(true, L"Stems", root), true);
                require(wait([&] { return !export_busy; }, 20s), "The track export did not finish");
            });
            // ADR-131: the same for whole mixes of several variants, which the confirmation names.
            checkpoint("allow-versions", [&] {
                const auto id = request(true, L"Mixes", root);
                require(live.pending_file()->files == 2 && live.pending_file()->content.starts_with("2 files: Original, Louder. "),
                        "The confirmation hides the versions it covers");
                live.decide_file(id, true);
                require(wait([&] { return !export_busy; }, 20s), "The export of versions did not finish");
            });
            // ADR-069: Allow All from one confirmation answers it and every later one of that client.
            checkpoint("allow-all-export", [&] {
                const auto id = request(true, L"Drop A 3.wav", root);
                bool refused = false;
                try { live.allow_all("unknown"); } catch (const Error& error) { refused = error.code == ErrorCode::missing; }
                require(refused && live.pending_file(), "An unknown request was allowed for the session");
                live.allow_all(id);
                require(wait([&] { return !export_busy; }, 20s), "The export allowed for the session did not finish");
            });
            checkpoint("outlive-grant", [&] {
                require(live.connections().size() == 2, "Expected the reader and the client with Allow All");
                live.advance_grant_clock(31min);
                live.tick();
                require(live.connections().size() == 1 && live.connections()[0].client.contains("Allow All"),
                        "Only the client with Allow All should outlive the ordinary time limit");
            });
            checkpoint("exited-client", [&] {
                // The requesting process has already exited, so its session access ends at once.
                require(live.pending().has_value(), "Expected the connection request of the exited client");
                live.allow_all(live.pending()->ticket);
                live.tick();
                require(live.connections().size() == 1, "Allow All outlived the client process");
            });
            checkpoint("ask-again", [&] {
                dispatch(live_revoke);
                require(live.connections().empty(), "Revoke All Access kept Allow All");
            });
            checkpoint("pair-again", [&] { approve(false); });
            checkpoint("cancel-export", [&] {
                live.decide_file(request(true, L"Cancelled.wav", root), true);
                cancel_wave_export();
                require(wait([&] { return !export_busy; }, 20s), "The cancelled export did not stop");
            });
            checkpoint("reopen", [&] {
                const auto markers = state.view.project->markers;
                require(markers.size() == 1 && markers.front().name == "Drop A", "The named section is absent");
                state.replace(Project{"Cleared", 120'000, 1, {}});
                require(load(outputs.getChildFile("Chosen.kj")) && state.view.project->markers == markers,
                        "The named section did not survive save and reopen");
                require(image(*this, folder.getChildFile("sections-lane.png"), 1), "Could not capture the sections lane");
            });
            // ADR-094: a project without a folder is asked about once even with Allow All, and never shares a folder.
            checkpoint("new-project", [&] { state.replace(Project{*state.view.project}); });
            checkpoint("pair-new", [&] {
                require(live.pending().has_value(), "Expected the client in the new project");
                live.allow_all(live.pending()->ticket);
                open_editor();
                state.apply_editors = [&] {
                    state.pending_editors = real_editors;
                    state.commit({RenameTrack{state.view.project->tracks.front().id, "Applied"}});
                    return true;
                };
            });
            const auto folder_name = std::filesystem::path(juce::String(state.display_name()).toWideCharPointer());
            checkpoint("first-export", [&] {
                const auto id = request(true, L"First.wav", root / folder_name, true);
                live.apply_editors(id);
                state.apply_editors = real_apply;
                require(live.pending_file() && live.pending_file()->editors.empty() && state.view.project->tracks.front().name == "Applied",
                        "The changes of the plug-in window were not applied before the export");
                live.decide_file(id, true);
                require(wait([&] { return !export_busy; }, 20s), "The first export did not finish");
            });
            checkpoint("done", [&] { stop_live(); });
            report_file.replaceWithText("PASS: confirmed Save As and WAV export, denial, timeout, conflict, cancellation, sections.");
            return 0;
        }
        if (history_workflow) {
            checkpoint("ordinary", [&] { approve(false); });
            checkpoint("historian", [&] { approve(false); });
            checkpoint("save", [&] { state.save(saved.getFullPathName().toWideCharPointer()); });
            checkpoint("peer", [&] { approve(false); });
            const auto pending = state.editor_pending;
            checkpoint("pending", [&] { state.editor_pending = [] { return true; }; });
            checkpoint("settled", [&] { state.editor_pending = pending; });
            checkpoint("returned", [&] {
                require(!state.dirty() && state.step_name(false) == "Variant: Main",
                        "Switching did not restore the saved arrangement as one undo step");
            });
            checkpoint("reopen", [&] {
                state.replace(Project{"Empty", 120'000, 1, {}});
                require(load(saved) && state.writer(), "Cannot reopen versioned project");
            });
            checkpoint("reopened", [&] { approve(false); });
            checkpoint("opened", [&] {
                require(state.dirty() && *initial != *state.view.project && state.step_name(false) == "Open Version",
                        "Opening a checkpoint must be unsaved and one undo step");
            });
            checkpoint("finish", [&] {
                require(load_project(saved.getFullPathName().toWideCharPointer()) == *initial,
                        "History modified the published file");
            });
            stop_live();
            report_file.replaceWithText("PASS: authorized musical history, replacement and reopen");
            return 0;
        }
        if (rack_workflow) {
            checkpoint("rack-read", [&] { approve(false); });
            checkpoint("rack-write", [&] { approve(false); });
            checkpoint("rack-edit", [&] {
                show_channel_rack();
                rack.choose_row(0);
                const auto* lane = rack.selected_lane();
                require(lane && rack.cell_at(rack.project(*lane), 0, *lane).note,
                        "MCP note is absent from the rack projection");
                rack.roll.onClick();
                require(state.selection.editing(*state.view.project).source->id == lane->source,
                        "MCP note source is absent from Piano Roll");
                rack.select_step(0, false);
                rack.velocity.setValue(66);
                rack.apply_velocity.onClick();
                require(image(*this, folder.getChildFile("mcp-channel-rack.png"), 1), "Could not capture MCP rack");
            });
            checkpoint("rack-final", [&] {
                const auto& placements = state.view.project->pattern_placements;
                require(placements.size() == 8 && placements.front().pattern != placements.back().pattern,
                        "MCP variation did not reach the arrangement");
                state.save(saved.getFullPathName().toWideCharPointer());
            });
            stop_live();
            report_file.replaceWithText("PASS: authorized MCP pattern edits reached the rack and Piano Roll. "
                                        "A rack velocity edit was published and the independent variation saved.");
            return 0;
        }
        if (asset_workflow) {
            require(initial->assets.size() == 4 && initial->assets.front().content, "Fixture audio was unavailable");
            state.selection.choose(initial->tracks.front().id, initial->tracks.front().clips.front().id, false);
            dispatch(assets_view);
            dispatch(mixer_view);
            checkpoint("assets-approve", [&] { approve(false); });
            checkpoint("assets-observe", [&] {
                auto* pan = control<juce::Slider>(mixer, "Track pan");
                require(pan && pan->getValue() == -35 && state.view.project->tracks.size() == initial->tracks.size() + 1,
                    "The external edit did not reach the workspace or mixer control");
                require(image(*this, folder.getChildFile("mcp-assets.png"), 1), "Could not capture the live asset workspace");
            });
            checkpoint("assets-undone", [&] {
                require(state.view.project->tracks == initial->tracks && state.view.project->sources == initial->sources &&
                        state.view.project->assets == initial->assets, "External undo did not restore the asset project");
            });
            // API-COV-001: a complete Sampler configuration made only through MCP persists exactly.
            const auto sampler_track = [&]() -> const Track& {
                const auto& tracks = state.view.project->tracks;
                const auto found = std::ranges::find(tracks, std::string("MCP Sampler"), &Track::name);
                require(found != tracks.end(), "The MCP sampler track is absent from the workspace");
                return *found;
            };
            DeviceState configured;
            checkpoint("assets-sampler-saved", [&] {
                configured = sampler_track().instrument;
                require(configured.type == "kj.sampler" && configured.schema == 4 && !configured.audio_bindings.empty(),
                        "The MCP sampler configuration did not reach the workspace");
                state.save(saved.getFullPathName().toWideCharPointer());
                const auto reopened = load_project(saved.getFullPathName().toWideCharPointer());
                const auto found = std::ranges::find(reopened.tracks, std::string("MCP Sampler"), &Track::name);
                require(found != reopened.tracks.end() && found->instrument == configured,
                        "The saved sampler configuration differs after reopening");
            });
            // API-007: items glued through MCP reach the workspace as one item that plays a new, saved asset.
            checkpoint("assets-glued", [&] {
                const auto& tracks = state.view.project->tracks;
                const auto glued = std::ranges::find(tracks, std::string("MCP Glue"), &Track::name);
                require(glued != tracks.end() && glued->regions.size() == 1, "The MCP glue did not reach the workspace");
                const auto* asset = find_asset(*state.view.project, glued->regions.front().asset);
                require(asset && asset->name.ends_with(" (glued)") && asset->content,
                        "The glued asset is not available in the workspace");
                state.save(saved.getFullPathName().toWideCharPointer());
                const auto reopened = load_project(saved.getFullPathName().toWideCharPointer());
                const auto* stored = find_asset(reopened, asset->id);
                require(stored && stored->availability() == AssetAvailability::available &&
                        stored->metadata == asset->metadata, "The glued asset did not persist");
            });
            checkpoint("assets-sampler-done", [&] {
                require(sampler_track().instrument == configured, "External redo did not restore the sampler configuration");
            });
            stop_live();
            report_file.replaceWithText("PASS: resource-aware MCP edits updated the desktop workspace and shared undo. "
                                        "A complete MCP sampler configuration saved, reopened and survived undo and redo.");
            return 0;
        }
        if (production) {
            const auto track = initial->tracks.front().id;
            state.selection.choose(track, initial->tracks.front().clips.front().id, false);
            dispatch(mixer_view);
            checkpoint("production-read", [&] { approve(false); });
            checkpoint("production-write", [&] { approve(false); });
            checkpoint("production-observe", [&] {
                auto* pan = control<juce::Slider>(mixer, "Track pan");
                auto* gain = control<juce::Slider>(mixer, "Track gain");
                require(pan && gain && pan->getValue() == -100 && gain->getValue() == -6,
                        "External commit did not update the actual mixer controls");
                require(image(*this, folder.getChildFile("mcp-mixer.png"), 1), "MCP mixer capture failed");
            });
            checkpoint("production-undo", [&] {
                dispatch(undo);
                auto* pan = control<juce::Slider>(mixer, "Track pan");
                require(pan && pan->getValue() == -18 && state.view.project->tracks.front().mix == initial->tracks.front().mix,
                        "GUI undo did not restore the external mix");
                transport.stop();
                state.save(saved.getFullPathName().toWideCharPointer());
            });
            checkpoint("production-done", [] {});
            stop_live();
            report_file.replaceWithText("PASS: authorized isolated production session, mixer reflected external commit and GUI undo.");
            return 0;
        }
        if (mode == "--verify-timeline") {
            checkpoint("timeline-read", [&] { approve(false); });
            checkpoint("timeline-write", [&] { approve(false); });
            arrangement.conductor = true;
            resized();
            bool hardware = false;
            checkpoint("timeline-play", [&] {
                hardware = transport.open();
                if (hardware) {
                    transport.seek({1650});
                    dispatch(play);
                    require(wait([&] { return transport.observed_signal(); }, 2s), "Timing callback did not produce audio");
                }
            });
            checkpoint("timeline-observe", [&] {
                require(state.dirty() && state.view.project->tempos.size() == 3 && state.view.project->meters.size() == 2,
                        "Timing transaction did not reach the workspace");
                if (hardware) require(transport.running() && transport.plan_ready() && transport.position().value >= 1650,
                                      "Timing plan change lost the active musical position");
                transport.pause();
                transport.seek({3840});
                if (hardware) {
                    transport.manager.closeAudioDevice();
                    transport.manager.restartLastAudioDevice();
                    transport.update(state.view.project);
                    require(transport.plan_ready() && !transport.running() && transport.position() == Tick{3840},
                            "Device restart did not recover the paused musical position under the timing map");
                }
                timerCallback();
                require(position.getText() == "2.1.1" && meter.getText() == "6/8" &&
                        effective_tempo.getText() == "156.250 BPM" && elapsed.getText() == "0:01.834",
                        "External timing map did not reach the transport labels");
                require(image(*this, folder.getChildFile("external-timing.png"), 1), "Could not capture external timing edit");
            });
            const auto profile = transport.profile();
            checkpoint("timeline-save", [&] {
                const auto snapshot = state.view.project;
                state.save(saved.getFullPathName().toWideCharPointer());
                require(!state.dirty() && load(saved) && *state.view.project == *snapshot,
                        "Externally edited timing map did not reopen unchanged");
            });
            checkpoint("timeline-done", [&] { stop_live(); });
            report_file.replaceWithText("PASS: external timing edits reached the desktop and reopened unchanged.\n" +
                (hardware ? "PASS: active timing plan publication on " + transport.device_text() + "\n" + profile :
                            juce::String("BLOCKED: hardware device unavailable.")));
            return 0;
        }
        if (mode == "--verify-patterns") {
            checkpoint("patterns-authorize", [&] { approve(false); });
            bool playback_observed = false;
            checkpoint("patterns-play", [&] {
                transport.toggle(state.view.project);
                playback_observed = wait([&] { return transport.observed_signal(); }, 2s);
            });
            checkpoint("patterns-edited-during-play", [&] {
                if (playback_observed)
                    require(transport.running() && transport.plan_ready(), "Linked edit interrupted the active plan");
                transport.stop();
            });
            checkpoint("patterns-save", [&] {
                const auto snapshot = state.view.project;
                state.save(saved.getFullPathName().toWideCharPointer());
                require(!state.dirty() && load(saved) && *state.view.project == *snapshot,
                        "Externally composed patterns did not reopen unchanged");
            });
            checkpoint("patterns-done", [&] { stop_live(); });
            report_file.replaceWithText("PASS: externally composed patterns saved and reopened through the desktop workspace.\n"
                + juce::String(playback_observed ? "PASS: hardware reference playback stayed active through the linked source edit."
                                                 : "BLOCKED: hardware playback was unavailable during the linked edit."));
            return 0;
        }
        const auto hold_dispatch = [&](const char* marker) {
            require(folder.getChildFile(juce::String(marker) + ".ready").create().wasOk(), "Cannot announce held dispatch");
            const auto deadline = std::chrono::steady_clock::now() + 3s;
            while (!folder.getChildFile(juce::String(marker) + ".release").existsAsFile()) {
                require(std::chrono::steady_clock::now() < deadline, "Client did not release held dispatch");
                juce::Thread::sleep(10);
            }
            juce::Thread::sleep(100);
        };
        if (mode == "--verify-render-analysis") {
            state.commit({SetTempo{125'000}});
            state.history(false);
            const auto baseline = state.view;
            const auto original = fixture.loadFileAsString();
            const auto selection = state.selection;
            const auto undo_available = state.history_available(false);
            const auto redo_available = state.history_available(true);
            const auto undo = [&] {
                require(keyPressed(juce::KeyPress('Z', juce::ModifierKeys::ctrlModifier, 'z')),
                        "GUI undo did not reach the workspace");
            };
            checkpoint("audio-edit-only", [&] { approve(true); });
            checkpoint("audio-render-only", [&] { approve(false); });
            checkpoint("audio-operator", [&] { approve(false); });
            checkpoint("audio-faults", [&] { approve(false); });
            checkpoint("audio-other", [&] { approve(false); });
            checkpoint("audio-invariants", [&] {
                require(state.view.project == baseline.project && state.view.revision == baseline.revision &&
                        state.view.project->next_id == baseline.project->next_id && state.dirty() &&
                        state.history_available(false) == undo_available && state.history_available(true) == redo_available &&
                        fixture.loadFileAsString() == original &&
                        state.selection.track == selection.track && state.selection.clip == selection.clip &&
                        state.selection.clips == selection.clips && state.selection.notes == selection.notes &&
                        !transport.running() && transport.position().value == 0 && !transport.device_status().attempted,
                        "Candidate evaluation changed the workspace, transport, device or fixture");
            });
            checkpoint("audio-observe-commit", [&] {
                const auto* source = locate(*state.view.project, {2}).source;
                require(state.view.revision > baseline.revision && source && source->notes.front().data.velocity < tone.data.velocity,
                        "The committed velocity did not reach the workspace");
            });
            checkpoint("audio-undo", [&] {
                undo();
                require(*state.view.project == *baseline.project && state.history_available(true),
                        "GUI undo did not restore the source snapshot");
            });
            juce::String profile_before, profile_during;
            bool hardware{};
            checkpoint("audio-play", [&] {
                hardware = transport.open();
                if (hardware) {
                    dispatch(play);
                    require(wait([&] { return transport.position().value > 400; }, 2s), "Playback did not progress");
                    profile_before = transport.profile();
                }
            });
            checkpoint("audio-gui-edit", [&] {
                dispatch(add_track);
                effective_tempo.showEditor();
                effective_tempo.getCurrentTextEditor()->setText("124.000", false);
                effective_tempo.hideEditor(false);
                require(state.view.project->initial_tempo() == 124'000, "Live tempo edit was not published");
            });
            checkpoint("audio-during-play", [&] {
                if (hardware) {
                    require(transport.running() && transport.position().value > 400,
                            "Offline audio work interrupted live playback");
                    profile_during = transport.profile();
                    dispatch(stop);
                }
            });
            checkpoint("audio-disconnected", [&] {
                require(live.connections().size() == 3, "Adapter disconnect did not revoke its grant");
            });
            checkpoint("audio-revoke", [&] { dispatch(live_revoke); });
            checkpoint("audio-reconnect", [&] { approve(false); });
            checkpoint("audio-replace", [&] { require(load(fixture, true), "Cannot reopen audio fixture"); });
            checkpoint("audio-expiring", [&] { approve(false); });
            checkpoint("audio-expire", [&] { live.advance_grant_clock(31min); });
            checkpoint("audio-closing", [&] { approve(false); });
            checkpoint("audio-done", [&] { stop_live(); });
            report_file.replaceWithText(
                "PASS: workspace snapshot, allocator, dirty state, undo/redo, selection, transport, device and fixture invariants.\n" +
                (hardware ? juce::String("PASS: live playback progressed with offline work. ") + transport.device_text() +
                    "\nBefore (cumulative): " + profile_before + "\nDuring (cumulative): " + profile_during
                    : juce::String("BLOCKED: hardware device unavailable.")));
            return 0;
        }
        if (mode == "--verify-transport") {
            state.commit({SetTempo{125'000}});
            state.history(false);
            const auto baseline = state.view;
            const auto original = fixture.loadFileAsString();
            const bool dirty = state.dirty();
            const bool undo_available = state.history_available(false);
            const bool redo_available = state.history_available(true);
            const auto hardware = [&] { return transport.device_status().rate != 0; };
            const auto gui_toggle = [&] {
                require(keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)), "Space did not reach shared transport");
            };
            const auto gui_seek = [&](int tick) {
                const auto x = header_width + static_cast<int>(arrangement.timeline.x(tick));
                arrangement.mouseDown(mouse(arrangement, {x, ruler_height / 2}));
            };
            checkpoint("transport-legacy", [&] { approve(true); });
            checkpoint("transport-observer", [&] { approve(false); });
            checkpoint("transport-operator", [&] { approve(false); });
            checkpoint("transport-faults", [&] { approve(false); });
            checkpoint("transport-human-pause", [&] {
                if (hardware()) {
                    require(transport.running() && play_button.getButtonText() == "Pause",
                            "External Play did not reach the GUI");
                    gui_toggle();
                    require(!transport.running(), "GUI could not pause external playback");
                }
            });
            float peak{};
            checkpoint("transport-human-play", [&] {
                require(transport.position().value == 960 && arrangement.playhead.value == 960,
                        "External Seek did not reach the GUI playhead");
                if (hardware()) {
                    gui_toggle();
                    require(wait([&] { return transport.position().value > 1040 && transport.observed_signal(); }, 2s),
                            "GUI playback did not resume from the external seek");
                    peak = transport.observed_playback_peak();
                }
            });
            checkpoint("transport-invariants", [&] {
                require(state.view.project == baseline.project && state.view.revision == baseline.revision &&
                        state.dirty() == dirty && state.history_available(false) == undo_available &&
                        state.history_available(true) == redo_available && fixture.loadFileAsString() == original,
                        "Runtime controls changed the project, history or fixture");
                if (hardware()) dispatch(play);
            });
            checkpoint("transport-edit", [&] {
                const auto& edited = locate(*state.view.project, {2}).source->notes.front();
                require(edited.data.velocity == 25, "The external edit did not reach the workspace");
                gui_seek(1920);
                if (hardware()) {
                    require(wait([&] {
                        const auto updated = transport.observed_playback_peak();
                        return transport.position().value > 1970 && updated > peak * 0.20f && updated < peak * 0.30f;
                    }, 2s), "The callback did not hear the revised plan after a GUI seek");
                }
            });
            checkpoint("transport-undo", [&] {
                keyPressed(juce::KeyPress('Z', juce::ModifierKeys::ctrlModifier, 'z'));
                require(*state.view.project == *baseline.project, "GUI undo did not recover the musical state");
                require(state.history_available(true), "GUI undo did not leave redo available");
            });
            checkpoint("transport-restart", [&] {
                if (hardware()) {
                    transport.manager.closeAudioDevice();
                    require(!transport.running() && transport.device_status().rate == 0,
                            "Device stop left playback active");
                    transport.manager.restartLastAudioDevice();
                    timerCallback();
                    require(hardware() && !transport.running(), "Device restart did not recover inactive output");
                }
            });
            const bool tested_hardware = hardware();
            const auto profiled_device = transport.device_text();
            checkpoint("transport-cancel", [&] { hold_dispatch("transport-cancel"); });
            checkpoint("transport-revoke", [&] {
                const auto playing = transport.running();
                dispatch(live_revoke);
                require(!playing || transport.running(), "Revocation stopped the musician's playback");
            });
            checkpoint("transport-empty", [&] {
                state.replace(Project{"Empty transport fixture", 120'000, 1, {}});
                require(transport.observation().mode == TransportMode::stopped && transport.position().value == 0,
                        "Document replacement retained transport state");
            });
            checkpoint("transport-expiring", [&] { approve(false); });
            checkpoint("transport-expire", [&] { live.advance_grant_clock(31min); });
            checkpoint("transport-reload", [&] { require(load(fixture, true), "Cannot reopen runtime fixture"); });
            checkpoint("transport-closing", [&] { approve(false); });
            checkpoint("transport-done", [&] {
                hold_dispatch("transport-done");
                stop_live();
                require(transport.position().value == 0, "A pending seek survived shutdown");
            });
            report_file.replaceWithText(
                "PASS: shared runtime, GUI playhead and persistent snapshot, allocator, history and file invariants.\n" +
                (tested_hardware ? juce::String("PASS: live callback signal, seek, plan replacement and device restart. ") +
                    profiled_device + "\n" + transport.profile() : juce::String("BLOCKED: hardware device unavailable.")));
            return 0;
        }
        if (mode == "--verify-mcp") checkpoint("deny", [&] {
            const auto pending = live.pending();
            require(pending.has_value(), "Expected an IPC pairing request to deny");
            require(wait([&] { return live_request.isVisible(); }, 2s), "A pending request is not visible in the main window");
            live.decide(pending->ticket, false, false);
            require(wait([&] { return !live_request.isVisible(); }, 2s), "An answered request is still announced");
        });
        checkpoint("read", [&] { approve(false); });
        checkpoint("write-a", [&] { approve(true); });
        checkpoint("write-b", [&] { approve(true); });
        checkpoint("gui-change", [&] { dispatch(add_track); });
        state.selection.choose({1}, {2}, false);
        state.selection.piano = true;
        state.publish();
        const auto box = roll.note_box(tone.data);
        const juce::Point<int> grip{keyboard_width + static_cast<int>(box.getX()) + 8,
                                   static_cast<int>(box.getCentreY())};
        const auto moved = grip.translated(48, 0);
        bool hardware{};
        float initial_peak{};
        checkpoint("gesture", [&] {
            roll.mouseDown(mouse(roll, grip));
            roll.mouseDrag(mouse(roll, moved, 1, grip, true));
            require(roll.gesture.has_value(), "Piano roll drag did not start");
            hardware = transport.open();
            if (hardware) {
                dispatch(play);
                require(wait([&] { return transport.position().value > 80 && transport.observed_signal(); }, 2s),
                        "No signal from the live workspace hardware callback");
                initial_peak = transport.observed_playback_peak();
            }
        });
        const auto velocity = [&] { return locate(*state.view.project, {2}).source->notes.front().data.velocity; };
        checkpoint("observe", [&] {
            require(velocity() == 25 && state.dirty() && state.selection.clip == ClipId{2},
                    "External note edit did not reach the workspace view");
            const auto edited = state.view.revision;
            roll.mouseUp(mouse(roll, moved, 1, grip, true));
            require(state.view.revision == edited, "A stale piano-roll drag modified the project");
            if (hardware) {
                require(wait([&] {
                    const auto peak = transport.observed_playback_peak();
                    return peak > initial_peak * 0.20f && peak < initial_peak * 0.30f;
                }, 2s), "The IPC velocity edit did not reach the active hardware playback plan");
                transport.seek({1920});
                require(wait([&] { return transport.position().value > 1970; }, 2s), "Seek did not advance");
            }
            require(image(*this, folder.getChildFile("external-edit.png"), 1), "Could not capture workspace after IPC edit");
        });
        checkpoint("undo", [&] {
            keyPressed(juce::KeyPress('Z', juce::ModifierKeys::ctrlModifier, 'z'));
            require(velocity() == 100, "GUI undo did not restore the external note edit");
        });
        checkpoint("redo", [&] {
            keyPressed(juce::KeyPress('Z', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::shiftModifier, 'Z'));
            require(velocity() == 25, "GUI redo did not restore the external edit");
            dispatch(stop);
            require(!transport.running() && transport.position().value == 0, "Stop did not reset the workspace transport");
            state.save(saved.getFullPathName().toWideCharPointer());
            require(!state.dirty() && *state.view.project == load_project(saved.getFullPathName().toWideCharPointer()),
                    "Saved project differs from the active session");
        });
        checkpoint("resume", [&] {
            if (hardware) {
                dispatch(play);
                require(wait([&] { return transport.position().value > 80 && transport.observed_playback_peak() > 0.01f; }, 2s),
                        "Could not restart callback playback before removing the note");
            }
        });
        checkpoint("silence", [&] {
            require(locate(*state.view.project, {2}).source->notes.empty() && state.selection.notes.empty(),
                    "External note removal did not reconcile the GUI selection");
            if (hardware)
                require(wait([&] { return transport.observed_playback_peak() == 0; }, 2s),
                        "Removed IPC note remained audible");
        });
        checkpoint("insert", [&] {
            require(locate(*state.view.project, {2}).source->notes.size() == 1, "IPC insert did not reach the workspace");
            if (hardware)
                require(wait([&] { return transport.observed_playback_peak() > 0.01f; }, 2s),
                        "Inserted IPC note did not enter the callback plan");
        });
        checkpoint("clip-edit", [&] {
            const auto view = locate(*state.view.project, {2});
            require(view.clip && view.clip->start.value == 960 && state.selection.clip == ClipId{2},
                    "Moved clip did not retain selection and position");
            state.selection.choose({1}, {}, false);
            const juce::Point<int> hit{header_width + static_cast<int>(arrangement.timeline.x(960)) + 8, ruler_height + 12};
            arrangement.mouseDown(mouse(arrangement, hit));
            arrangement.mouseUp(mouse(arrangement, hit));
            require(state.selection.clip == ClipId{2}, "Arrangement hit testing did not use the moved clip");
            dispatch(stop);
        });
        checkpoint("cancel", [&] { hold_dispatch("cancel"); });
        checkpoint("script-stop", [&] {
            require(wait([&] { return script_stop.isVisible() && status.getText().contains("Endless"); }, 3s),
                    "The footer did not name the running script and offer to stop it");
            require(image(*this, folder.getChildFile("script-footer.png"), 1), "Could not capture the running script");
            script_stop.onClick();
            require(wait([&] { return !script_stop.isVisible() && !live.running_script(); }, 3s), "Stop did not end the script");
        });
        checkpoint("replace", [&] {
            require(load(saved) && velocity() == 25 && state.view.revision == 0, "Saved fixture did not reopen");
        });
        checkpoint("read-again", [&] { approve(false); });
        checkpoint("revoke", [&] { dispatch(live_revoke); });
        checkpoint("expiring", [&] { approve(false); });
        checkpoint("expire-grant", [&] { live.advance_grant_clock(31min); });
        checkpoint("expire-pairing", [&] { live.advance_grant_clock(LiveSession::approval_window + 1min); });
        checkpoint("final-write", [&] { approve(true); });
        checkpoint("shutdown", [&] {
            const auto before = state.view.revision;
            hold_dispatch("shutdown");
            stop_live();
            require(state.view.revision == before, "Shutdown published a queued request");
        });
        report_file.replaceWithText(
            "PASS: workspace unsaved edit, stale gesture, external refresh, Ctrl+Z, Ctrl+Shift+Z, save/reopen, seek/stop when device available.\n" +
            (hardware ? "PASS: silent hardware callback consumed the updated playback plan. " + transport.device_text()
                      : "BLOCKED: hardware endpoint unavailable. " + transport.error()));
        return 0;
    } catch (const std::exception& error) {
        stop_live();
        report_file.replaceWithText("FAIL: " + juce::String(error.what()));
        return 1;
    }
}
#endif

} // namespace kj::ui

#ifdef KJ_VST3_HOST
#include "../vst3/fixture_editor.hpp"
int kj::ui::Workspace::verify_instrument_interaction(const juce::File& folder, const std::string& type) {
    using namespace std::chrono_literals;
    const auto log = folder.getChildFile("interaction.txt");
    const auto track = TrackId{state.commit({AddTrack{"Instrument interaction"}}).front()};
    state.commit({AssignInstrument{track, type}});
    show_device_editor(track);
    if (!editor_session.phase || !transport.open()) throw std::runtime_error("Editor or endpoint unavailable");
    const auto clip = ClipId{state.commit({AddClip{track, "Repeat", {}, {384000}}}).front()};
    std::vector<Command> phrase;
    for (int i = 0; i < 400; ++i) phrase.emplace_back(AddNote{clip, {{960 * i}, {840}, 60, 100}});
    state.commit(phrase, state.view.revision);
    transport.toggle(state.view.project);
    auto previous = state.view.revision;
    auto last = std::chrono::steady_clock::now();
    const auto end = last + 180s;
    while (editor_session.phase && std::chrono::steady_clock::now() < end) {
        MSG event{};
        while (PeekMessageW(&event, nullptr, 0, 0, PM_REMOVE)) {
            if (event.message == WM_QUIT) throw std::runtime_error("Interrupted");
            TranslateMessage(&event);
            DispatchMessageW(&event);
        }
        const auto now = std::chrono::steady_clock::now();
        if (previous != state.view.revision || now - last >= 1s) {
            last = now;
            previous = state.view.revision;
            log.appendText("tick " + juce::String(transport.position().value) + " revision " + juce::String(previous) +
                " schedules " + juce::String(transport.schedule_count()) + " peak " +
                juce::String(transport.meter(track).peak.left, 5) + "\n");
        }
        juce::Thread::sleep(2);
    }
    if (!synchronize_device(true)) throw std::runtime_error("Pending editor at end of interaction");
    const std::filesystem::path path(folder.getChildFile("interaction.kj").getFullPathName().toWideCharPointer());
    state.save(path);
    const auto reopened = load_project(path);
    if (reopened.tracks.front().instrument != state.view.project->tracks.front().instrument)
        throw std::runtime_error("Saved instrument changed");
    const auto restored = render_production_signal(reopened,
        {48'000, TickRange{{}, {3840}}, true, &transport.domain()}, state.devices).audio;
    int peak = 0;
    for (const auto sample : restored.stereo) peak = std::max(peak, std::abs(int(sample)));
    log.appendText("Reopened PCM16 peak " + juce::String(peak) + "\n");
    transport.begin_shutdown();
    while (!transport.drained()) juce::Thread::sleep(2);
    log.appendText(transport.profile() + " owner max us " + juce::String(transport.domain().longest_owner_us()) +
        " peak retiring " + juce::String(static_cast<int>(transport.domain().peak_retiring())) + "\n");
    return 0;
}

int kj::ui::Workspace::verify_effect_live(const juce::File& folder, const std::string& instrument_type,
                                         const std::string& effect_type) {
    using namespace std::chrono_literals;
    const auto log = folder.getChildFile("desktop-live.txt");
    try {
        struct Event {
            HANDLE value;
            ~Event() { if (value) CloseHandle(value); }
        };
        const auto prefix = juce::String("Local\\KJEffectTest") + juce::String::toHexString(GetCurrentProcessId());
        const Event crash{CreateEventW(nullptr, FALSE, FALSE, (prefix + "Crash").toWideCharPointer())};
        const Event hang{CreateEventW(nullptr, FALSE, FALSE, (prefix + "Hang").toWideCharPointer())};
        const Event synth_crash{CreateEventW(nullptr, FALSE, FALSE, (prefix + "SynthCrash").toWideCharPointer())};
        const Event synth_hang{CreateEventW(nullptr, FALSE, FALSE, (prefix + "SynthHang").toWideCharPointer())};
        require(crash.value && hang.value && synth_crash.value && synth_hang.value &&
                SetEnvironmentVariableW(L"KJ_TEST_FX_EVENT", prefix.toWideCharPointer()) &&
                SetEnvironmentVariableW(L"KJ_TEST_FX_BUSY_US", L"500"),
                "Could not arm effect verification");
        setSize(1280, 800);
        const auto track = TrackId{state.commit({AddTrack{"Recovery"}}).front()};
        state.commit({AssignInstrument{track, instrument_type}});
        const auto clip = ClipId{state.commit({AddClip{track, "Sustained", {}, {115200}}}).front()};
        // The restarted instrument must receive the next real onset. It must
        // not replay already elapsed notes or synthesize an unpaired note-on.
        std::vector<Command> phrase;
        for (int tick = 0; tick < 115200; tick += 1920)
            phrase.emplace_back(AddNote{clip, {{tick}, {1920}, 60, 100}});
        const auto* instrument = state.devices.find(instrument_type);
        require(instrument && instrument->isolated_processing, "Instrument is not isolated");
        const auto level = std::ranges::find(instrument->parameters, "Level", &ParameterDescriptor::label);
        require(level != instrument->parameters.end(), "Missing fixture level");
        phrase.emplace_back(SetDeviceParameter{track, std::string(level->id), 0.5});
        phrase.emplace_back(AddInsert{track.value, effect_type, 0});
        state.commit(phrase, state.view.revision);
        const auto slot = state.view.project->tracks.front().inserts.front().id;
        const auto* provider = state.devices.processor_effect(effect_type);
        const auto gain = std::ranges::find(provider->parameters, "Gain", &ParameterDescriptor::label);
        require(gain != provider->parameters.end(), "Missing effect gain");
        state.commit({SetInsertParameter{track.value, slot, std::string(gain->id), 0.25}});
        state.offers.list = [effect_type] { return std::vector<DeviceOffer>{{effect_type, "KJ ABI Effect", "KJ", false}}; };
        const auto snapshot = state.view;
        transport.verify_device(48000, 512);
        // Keep the actual desktop transport, graph, meter and pipe. A deterministic
        // endpoint drives its normal callback even on a runner without hardware.
        std::jthread endpoint([this](std::stop_token token) {
            std::array<float, 512> l{}, r{};
            while (!token.stop_requested()) {
                transport.verify_callback(l, r);
                std::this_thread::sleep_for(10ms);
            }
        });
        dispatch(live_enable);
        require(live.enabled() && folder.getChildFile("ready").create().wasOk(), "Effect endpoint unavailable");
        const auto wait = [&](auto condition) {
            const auto limit = std::chrono::steady_clock::now() + 40s;
            do {
                timerCallback();
                if (const auto pending = live.pending(); pending && pending->label == "KJ MCP adapter")
                    live.decide(pending->ticket, true, true);
                if (condition()) return;
                juce::Thread::sleep(5);
            } while (std::chrono::steady_clock::now() < limit);
            throw std::runtime_error("Effect desktop step timed out");
        };
        const auto step = [&](const char* name, auto action) {
            wait([&] { return folder.getChildFile(juce::String(name) + ".request").existsAsFile(); });
            action();
            require(folder.getChildFile(juce::String(name) + ".done").create().wasOk(), "Missing step acknowledgement");
        };
        const auto sounding = [&] { return std::abs(transport.observed_playback_peak() - 0.125f) < 0.00001f; };
        const auto unchanged = [&] {
            require(state.view.project == snapshot.project && state.view.revision == snapshot.revision &&
                    state.history_available(false) && !state.history_available(true) && state.dirty(),
                    "Runtime recovery changed the project");
        };
        fx_chain.setSize(500, 440);
        fx_chain.show(track.value);
        const auto fault = [&](HANDLE event) {
            require(transport.running() && sounding(), "Missing committed signal before fault");
            require(SetEvent(event) != 0, "Fault trigger failed");
        };
        const auto editor_event = prefix + "Editor";
        const Event trigger{CreateEventW(nullptr, TRUE, FALSE, editor_event.toWideCharPointer())};
        require(trigger.value && SetEnvironmentVariableW(L"KJ_TEST_EDITOR_EVENT", editor_event.toWideCharPointer()),
                "Could not arm editor faults");
        if (folder.getChildFile("editor-test").existsAsFile()) {
            const auto directory = folder.getChildFile(juce::Uuid().toString());
            directory.createDirectory();
            log.replaceWithText("Workspace editor containment\n");
            transport.toggle(state.view.project);
            wait([&] { return transport.running() && sounding(); });
            const auto generations = [&] {
                std::vector<std::uint64_t> ids;
                for (const auto& record : transport.hosting(*state.view.project))
                    if (!record.faults && std::string_view(record.state) == "running") ids.push_back(record.generation);
                return ids;
            };
            const auto original = generations();
            require(original.size() == 2, "Audio hosts missing");
            std::int64_t longest{};
            const auto timed = [&](auto operation) {
                const auto before = std::chrono::steady_clock::now();
                operation();
                const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - before).count();
                longest = std::max<std::int64_t>(longest, elapsed);
                return juce::String(static_cast<juce::int64>(elapsed));
            };
            for (const bool effect : {true, false}) {
                auto& editor = effect ? fx_session : editor_session;
                const auto open = [&] {
                    if (effect) show_fx_editor(track.value, slot);
                    else show_device_editor(track);
                };
                const auto discard = [&] {
                    if (effect) close_fx_editor();
                    else close_device_editor();
                };
                const auto ready = [&] { return editor.phase && editor.phase() == EditorPhase::open; };
                for (const auto* phase : {L"Ccreate", L"Hcreate", L"Cidle", L"Hidle", L"Cgesture", L"Hgesture",
                                          L"Ccapture", L"Hcapture", L"Cmonitor", L"Hmonitor", L"Cpreview", L"Hpreview", L"Cclose", L"Hclose"}) {
                    const auto stage = std::wstring_view(phase).substr(1);
                    if ((!effect && stage == L"monitor") || (effect && stage == L"preview")) continue;
                    log.appendText((effect ? "FX " : "Instrument ") + juce::String(phase) + " ");
                    require(SetEnvironmentVariableW(L"KJ_TEST_EDITOR_PHASE", phase) != 0, "Editor phase");
                    transport.seek({0});
                    wait(sounding);
                    if (stage == L"create") SetEvent(trigger.value);
                    const auto start = transport.position();
                    log.appendText("open_us=" + timed(open));
                    if (stage != L"create") {
                        wait(ready);
                        SetEvent(trigger.value);
                        if (stage == L"gesture")
                            kj::test::edit_fixture_level(kj::test::fixture_window(effect), 1);
                        if (stage == L"preview") {
                            const auto hwnd = kj::test::fixture_window(effect);
                            require(kj::test::edit_fixture_level(hwnd, 1), "Could not start preview");
                            wait([&] { return transport.parameter_preview() &&
                                std::abs(transport.observed_playback_peak() - 0.1875f) < 0.00001f; });
                            kj::test::edit_fixture_level(hwnd, 5);
                        }
                        if (stage == L"capture") {
                            log.appendText(" capture_us=" + timed([&] {
                                try { state.require_synchronized(); }
                                catch (const Error& e) { require(e.code == ErrorCode::conflict, "Wrong capture error"); }
                            }));
                        }
                        if (stage == L"close") log.appendText(" close_us=" + timed([&] { request_editor_close(effect, false); }));
                    }
                    wait([&] { return WaitForSingleObject(trigger.value, 0) == WAIT_TIMEOUT; });
                    if (stage != L"close") {
                        const auto expected = *phase == L'C' ? EditorPhase::failed : EditorPhase::unresponsive;
                        wait([&] { return editor.phase && editor.phase() == expected; });
                        if (*phase == L'H') {
                            require(state.editor_pending(), "Stalled editor lost pending flag");
                            log.appendText(" discard_us=" + timed(discard));
                        }
                    }
                    wait([&] { return transport.position() > start && sounding(); });
                    require(!state.editor_pending() && !transport.parameter_preview() && !transport.effect_tap().slot.load(),
                            "Orphaned editor state");
                    require(transport.running() && generations() == original && state.view.project == snapshot.project &&
                            state.view.revision == snapshot.revision && state.history_available(false) && !state.history_available(true),
                            "Editor fault changed the audio hosts or project");
                    const auto file = directory.getChildFile((effect ? "fx-" : "synth-") + juce::String(phase) + ".kj");
                    const auto path = std::filesystem::path(file.getFullPathName().toWideCharPointer());
                    save_project_to(path, {});
                    require(load_project(path) == *snapshot.project, "Editor fault lost the project");
                    SetEnvironmentVariableW(L"KJ_TEST_EDITOR_PHASE", nullptr);
                    open();
                    wait(ready);
                    log.appendText(" differs_us=" + timed([&] { require(!editor.differs(), "Reopened editor differs"); }));
                    log.appendText(" checkpoint_us=" + timed(editor.checkpoint) + " PASS\n");
                    discard();
                }
            }
            transport.stop();
            endpoint.request_stop();
            endpoint.join();
            stop_live();
            show_fx_editor(track.value, slot);
            wait([&] { return fx_session.phase && fx_session.phase() == EditorPhase::open; });
            const auto handle = kj::test::fixture_window(true);
            require(kj::test::edit_fixture_level(handle, 1), "No effect gesture");
            wait([&] { return state.editor_pending(); });
            require(kj::test::edit_fixture_level(handle, 2), "No effect release");
            wait([&] { return state.view.revision == snapshot.revision + 1; });
            const auto edited = state.view.project;
            require(*edited != *snapshot.project && !fx_session.differs(), "Effect checkpoint missing");
            state.history(false);
            require(*state.view.project == *snapshot.project && !fx_session.differs(), "Effect undo failed");
            state.history(true);
            require(*state.view.project == *edited && !fx_session.differs(), "Effect redo failed");
            close_fx_editor();
            transport.begin_shutdown();
            wait([&] { return transport.drained(); });
            log.appendText("PASS effect checkpoint, undo, redo. Max timed owner call us " +
                           juce::String(static_cast<juce::int64>(longest)) + "\n");
            return 0;
        }
        step("editor-hang", [&] {
            // The loads are measured by now. The render that follows has a time limit and starts its own, quick effect.
            SetEnvironmentVariableW(L"KJ_TEST_FX_BUSY_US", nullptr);
            SetEnvironmentVariableW(L"KJ_TEST_EDITOR_PHASE", L"Hidle");
            show_fx_editor(track.value, slot);
            wait([&] { return fx_session.phase && fx_session.phase() == EditorPhase::open; });
            SetEvent(trigger.value);
            wait([&] { return fx_session.phase() == EditorPhase::unresponsive; });
        });
        step("editor-discard", [&] {
            close_fx_editor();
            SetEnvironmentVariableW(L"KJ_TEST_EDITOR_PHASE", nullptr);
            unchanged();
            require(!state.editor_pending() && !transport.effect_tap().slot.load(), "Hung effect stayed pending");
            show_fx_editor(track.value, slot);
            show_device_editor(track);
            wait([&] { return editor_session.phase && fx_session.phase &&
                editor_session.phase() == EditorPhase::open && fx_session.phase() == EditorPhase::open; });
        });
        step("crash", [&] { fault(crash.value); });
        step("inspect", [&] {
            unchanged();
            require(transport.running() && transport.observed_playback_peak() == 0, "Crashed effect leaked audio");
            fx_chain.refresh_timing();
            auto* button = control<juce::TextButton>(fx_chain, "Restart insert 1");
            require(button && button->isVisible() && button->isEnabled(), "Missing FX restart");
            require(image(fx_chain, folder.getChildFile("fault.png"), 1.f), "FX capture failed");
            const auto saved = std::filesystem::path(folder.getChildFile("crashed.kj").getFullPathName().toWideCharPointer());
            ProjectStorage(saved).save(*state.view.project);
            require(load_project(saved) == *snapshot.project, "Faulted project could not reopen");
        });
        step("hang", [&] { unchanged(); fault(hang.value); });
        step("restart-ui", [&] {
            unchanged();
            require(transport.running() && transport.observed_playback_peak() == 0, "Hung effect leaked audio");
            fx_chain.refresh_timing();
            auto* button = control<juce::TextButton>(fx_chain, "Restart insert 1");
            require(button && button->isEnabled(), "Missing FX recovery control");
            button->onClick();
        });
        step("synth-crash", [&] { unchanged(); fault(synth_crash.value); });
        step("synth-inspect", [&] {
            unchanged();
            require(transport.running() && transport.observed_playback_peak() == 0, "Crashed instrument leaked audio");
            instrument_editor.show(track);
            instrument_editor.refresh_host(transport.hosting(*state.view.project));
            auto* button = control<juce::TextButton>(instrument_panel, "Restart instrument");
            require(button && button->isVisible() && button->isEnabled(), "Missing instrument restart");
            require(image(instrument_editor, folder.getChildFile("instrument-fault.png"), 1.f), "Instrument capture failed");
        });
        step("synth-hang", [&] { unchanged(); fault(synth_hang.value); });
        step("synth-restart-ui", [&] {
            unchanged();
            require(transport.running() && transport.observed_playback_peak() == 0, "Hung instrument leaked audio");
            instrument_editor.refresh_host(transport.hosting(*state.view.project));
            auto* button = control<juce::TextButton>(instrument_panel, "Restart instrument");
            require(button && button->isEnabled(), "Missing instrument recovery control");
            button->onClick();
        });
        step("recovered", [&] {
            unchanged();
            require(sounding(), "Restart did not restore committed gain");
            require(editor_session.phase && fx_session.phase && editor_session.phase() == EditorPhase::open &&
                    fx_session.phase() == EditorPhase::open, "Audio recovery closed a presentation window");
            require(synchronize_device(true), "Could not close the independent presentation windows");
        });
        step("finish", [&] {
            transport.stop();
            unchanged();
            state.history(false);
            require(state.view.project->tracks.front().inserts.front().state.parameters.empty(), "Restart altered undo");
            state.history(true);
            require(*state.view.project == *snapshot.project, "Restart altered redo");
        });
        // An edit during playback replaces the schedule and keeps both isolated processes.
        const auto running = [&] {
            std::vector<std::uint64_t> generations;
            for (const auto& host : transport.hosting(*state.view.project))
                if (std::string_view(host.mode) == "isolated" && std::string_view(host.state) == "running")
                    generations.push_back(host.generation);
            return generations;
        };
        wait([&] { return transport.plan_ready(); });
        const auto hosts = running();
        const auto schedules = transport.schedule_count();
        require(hosts.size() == 2, "Isolated devices are not running before the edit");
        transport.toggle(state.view.project);
        wait(sounding);
        state.commit({SetTempo{100'000}});
        wait([&] { return transport.schedule_count() > schedules && transport.plan_ready() && sounding(); });
        require(transport.running() && running() == hosts, "An edit restarted an unchanged plug-in");
        transport.stop();
        state.history(false);
        endpoint.request_stop();
        endpoint.join();
        stop_live();
        require(load(folder.getChildFile("crashed.kj")) && *state.view.project == *snapshot.project,
                "The workspace failed to reopen the saved slot");
        fx_chain.show(track.value);
        auto* bypass = control<juce::TextButton>(fx_chain, "Bypass");
        require(bypass && bypass->isEnabled(), "Bypass unavailable on reopen");
        bypass->onClick();
        const auto& preserved = state.view.project->tracks.front().inserts.front();
        require(preserved.bypass && preserved.id == slot &&
                preserved.state == snapshot.project->tracks.front().inserts.front().state,
                "Bypass changed slot identity or lost its committed state");
        transport.begin_shutdown();
        wait([&] { return transport.drained(); });
        log.replaceWithText("PASS instrument and effect exit 71, hang, runtime and panel restart, gain, history and recovery");
        return 0;
    } catch (const std::exception& e) {
        log.replaceWithText("FAIL " + juce::String(e.what()));
        return 1;
    }
}

int kj::ui::Workspace::verify_vst3_live(const juce::File& folder) {
    using namespace std::chrono_literals;
    const auto report = folder.getChildFile("desktop-live.txt");
    try {
        setSize(1280, 800);
        dispatch(live_enable);
        if (!live.enabled() || folder.getChildFile("ready").create().failed())
            throw std::runtime_error("Could not start the test endpoint");
        const auto wait = [&](auto condition) {
            // A marker can follow a candidate, a committed render and their
            // analyses. Each render starts an independent instrument process.
            const auto deadline = std::chrono::steady_clock::now() + 45s;
            while (std::chrono::steady_clock::now() < deadline) {
                timerCallback();
                if (const auto pending = live.pending(); pending && pending->label == "KJ MCP adapter")
                    live.decide(pending->ticket, true, true);
                // The client names what the musician refuses.
                if (const auto file = live.pending_file()) live.decide_file(file->id, file->path.stem() != L"Refused");
                if (condition()) return;
                juce::Thread::sleep(5);
            }
            throw std::runtime_error("VST3 desktop test step timed out");
        };
        live.file_actions.projects_folder = [root = file_path(folder)] { return root; };
        const auto checkpoint = [&](const char* name, auto action) {
            wait([&] { return folder.getChildFile(juce::String(name) + ".request").existsAsFile(); });
            action();
            if (folder.getChildFile(juce::String(name) + ".done").create().failed())
                throw std::runtime_error("Could not acknowledge desktop step");
        };
        bool has_device = false;
        checkpoint("editor", [&] {
            if (state.view.project->tracks.size() != 1 || !state.view.project->sources.empty())
                throw std::runtime_error("Expected blank track before editor setup");
            const auto track = state.view.project->tracks.front().id;
            WorkspaceState selection(state.devices);
            selection.commit({AddTrack{"Selector"}});
            InstrumentEditor selector(selection, theme);
            selector.show(selection.view.project->tracks.front().id);
            auto* type = control<juce::ComboBox>(selector, "Instrument type");
            if (!type) throw std::runtime_error("Missing instrument selector");
            type->setText("KJ ABI Instrument", juce::sendNotificationSync);
            const auto& chosen = selection.view.project->tracks.front().instrument;
            if (chosen.type != state.view.project->tracks.front().instrument.type ||
                !chosen.parameters.empty() || chosen.opaque.size() < 240 * 1024)
                throw std::runtime_error("Sparse GUI assignment fabricated parameter values");
            show_device_editor(track);
            wait([&] { return editor_session.phase && editor_session.phase() == EditorPhase::open; });
            if (!kj::test::fixture_window()) throw std::runtime_error("Original editor was not shown");
            has_device = transport.open();
            if (has_device) {
                audition_note(60, 100, track);
                wait([&] { return transport.observed_audition(); });
            } else if (folder.getChildFile("audio-device-blocked").replaceWithText(transport.error()) == false) {
                throw std::runtime_error("Could not record the unavailable audio endpoint");
            }
        });
        checkpoint("rack", [&] {
            if (state.view.project->patterns.size() != 1) throw std::runtime_error("Expected a shared MIDI pattern");
            const auto& pattern = state.view.project->patterns.front();
            state.selection.pattern = pattern.id;
            show_channel_rack();
            rack.choose_row(0);
            const auto* lane = rack.selected_lane();
            if (!lane || lane->track != edited_track || !rack.cell_at(rack.project(*lane), 0, *lane).note)
                throw std::runtime_error("VST3 note missing from Channel Rack");
            rack.roll.onClick();
            if (!state.selection.editing(*state.view.project).source ||
                state.selection.editing(*state.view.project).source->id != lane->source)
                throw std::runtime_error("VST3 lane did not reach Piano Roll");
            dispatch(mixer_view);
            if (!show_mixer) throw std::runtime_error("Mixer did not open for the pattern");
        });
        checkpoint("check-editor", [&] {
            if (!editor_session.phase || editor_session.differs())
                throw std::runtime_error("Independent candidate disturbed the editor");
        });
        juce::String metrics;
        // Observe through the real message timer, without the accelerated harness tick.
        const auto await_peak = [&](float level) {
            const auto deadline = std::chrono::steady_clock::now() + 2s;
            while (transport.meter(edited_track).peak.left < level) {
                if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("No live parameter response");
                MSG event{};
                while (PeekMessageW(&event, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&event);
                    DispatchMessageW(&event);
                }
                juce::Thread::sleep(1);
            }
        };
        checkpoint("gesture", [&] {
            const auto prior = state.view.revision;
            if (has_device) wait([&] { return transport.running() && transport.meter(edited_track).peak.left > 0.19f; });
            const auto plans = transport.schedule_count();
            const auto start = std::chrono::steady_clock::now();
            if (!editor_session.phase || !kj::test::edit_fixture_level(kj::test::fixture_window(), 1))
                throw std::runtime_error("Gesture could not start");
            wait([&] { return editor_session.dirty(); });
            if (has_device) {
                await_peak(0.74f);
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
                metrics = "Trigger through callback meter " + juce::String(static_cast<int>(ms.count())) + " ms. ";
            }
            if (state.view.revision != prior || !editor_session.dirty())
                throw std::runtime_error("Gesture committed before release");
            if (!kj::test::edit_fixture_level(kj::test::fixture_window(), 5)) throw std::runtime_error("Second gesture update missed");
            if (has_device) await_peak(0.89f);
            if (!kj::test::edit_fixture_level(kj::test::fixture_window(), 2)) throw std::runtime_error("Missing release");
            wait([&] { return state.view.revision == prior + 1; });
            if (!editor_session.phase || editor_session.dirty() || (has_device &&
                (!transport.running() || plans != transport.schedule_count() || transport.active_revision() != prior + 1)))
                throw std::runtime_error("Editor, schedule or transport lost at release");
            if (has_device) metrics += "No schedule rebuild during gesture. ";
        });
        const auto trigger = [&](UINT_PTR action) {
            if (!editor_session.phase || !kj::test::edit_fixture_level(kj::test::fixture_window(), action))
                throw std::runtime_error("Missed fixture editor event");
        };
        checkpoint("pending-editor", [&] {
            if (!editor_session.phase || editor_session.differs()) throw std::runtime_error("API history lost the editor");
            if (has_device) wait([&] { return transport.plan_ready(); });
            const auto prior = state.view.revision;
            trigger(1);
            wait([&] { return editor_session.dirty(); });
            const auto conflict = [](auto action) {
                try { action(); } catch (const Error& e) { if (e.code == ErrorCode::conflict) return; throw; }
                throw std::runtime_error("Pending editor lost ownership");
            };
            conflict([&] { state.commit({RemoveTrack{edited_track}}); });
            conflict([&] { state.commit({AssignInstrument{edited_track, state.view.project->tracks.back().instrument.type}}); });
            conflict([&] { state.history(false); });
            conflict([&] { state.replace(Project{"Replacement", 120'000, 1, {}}); });
            timerCallback();
            if (has_device && (!transport.parameter_preview() || transport.active_revision()))
                throw std::runtime_error("Uncommitted preview claimed a revision");
            trigger(7);
            trigger(2);
            wait([&] { return !editor_session.dirty(); });
            if (state.view.revision != prior || transport.parameter_preview())
                throw std::runtime_error("Gesture returning to baseline did not reconcile");
            if (has_device) wait([&] { return transport.plan_ready(); });
            trigger(1);
            wait([&] { return editor_session.dirty(); });
            trigger(6);
            trigger(2);
            timerCallback();
            if (!editor_session.dirty() || synchronize_device(false) || transport.parameter_preview() ||
                state.view.revision != prior) throw std::runtime_error("Capture failure retained the preview");
            close_device_editor();
            show_device_editor(edited_track);
            if (has_device) wait([&] { return transport.plan_ready(); });
            wait([&] { return editor_session.phase && editor_session.phase() == EditorPhase::open; });
            trigger(1);
            wait([&] { return editor_session.dirty(); });
        });
        checkpoint("save", [&] {
            const auto prior = state.view.revision;
            // #245: the musician sees which window the agent waits for, and settles it there.
            timerCallback();
            if (!editor_wait.isVisible() || !editor_wait_apply.isVisible() || !editor_wait_close.isVisible() ||
                !editor_wait.getText().contains(" waits for \"") ||
                !editor_wait.getText().contains(juce::String::fromUTF8(state.view.project->tracks.front().name.c_str())))
                throw std::runtime_error("The refused agent edit did not show which window it waits for");
            if (!image(*this, folder.getChildFile("editor-wait.png"), 1.f)) throw std::runtime_error("Waiting notice capture failed");
            if (!kj::test::edit_fixture_level(kj::test::fixture_window(), 2)) throw std::runtime_error("Missing gesture end");
            wait([&] { return !editor_session.phase || editor_session.phase() == EditorPhase::open; });
            editor_wait_apply.onClick();
            timerCallback();
            if (state.view.revision != prior + 1 || editor_wait.isVisible() || live.waiting_editors())
                throw std::runtime_error("Apply did not put the changes into the project once");
            const std::filesystem::path path(folder.getChildFile("saved.kj").getFullPathName().toWideCharPointer());
            save_project_to(path, {});
            if (state.dirty() || !std::filesystem::exists(path) || state.view.revision != prior + 1 || !editor_session.phase ||
                load_project(path).tracks.front().instrument != state.view.project->tracks.front().instrument)
                throw std::runtime_error("Pending editor state did not reach the saved revision");
        });
        checkpoint("stress", [&] {
            if (!has_device) return;
            state.commit({SetTrackMute{state.view.project->tracks.back().id, false}});
            wait([&] { return transport.plan_ready(); });
            transport.stop();
            transport.toggle(state.view.project);
            wait([&] { return transport.running(); });
            const auto plans = transport.schedule_count();
            const auto prior = state.view.revision;
            const auto start = transport.position();
            std::int64_t maximum = 0;
            const auto service = editor_session.service;
            editor_session.service = [&](const ParameterSink& sink) {
                const auto begin = std::chrono::steady_clock::now();
                service(sink);
                maximum = std::max<std::int64_t>(maximum, std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - begin).count());
            };
            for (int i = 0; i < 40; ++i) {
                trigger(1);
                timerCallback();
                if (i % 2 == 0) trigger(5);
                trigger(2);
                wait([&] { return state.view.revision > prior + i; });
                if (state.view.revision != prior + i + 1 || !transport.running() ||
                    transport.schedule_count() != plans || transport.parameter_preview())
                    throw std::runtime_error("Repeated gestures lost continuity or a checkpoint");
            }
            editor_session.service = service;
            if (transport.position() <= start) throw std::runtime_error("Playback stalled");
            metrics += transport.device_text() + ". 40 releases, zero schedule replacements, max service including checkpoint us " +
                juce::String(static_cast<juce::int64>(maximum)) + ". ";
            trigger(1);
            timerCallback();
            trigger(4);
            trigger(2);
            wait([&] { return transport.plan_ready() && !editor_session.dirty(); });
            if (transport.schedule_count() == plans || transport.parameter_preview())
                throw std::runtime_error("Hidden preset change reused the schedule");
            trigger(1);
            timerCallback();
            transport.seek({480});
            transport.stop();
            transport.loop_pattern(state.view.project->patterns.front().id, state.view.project);
            wait([&] { return transport.plan_ready(); });
            transport.manager.closeAudioDevice();
            transport.manager.restartLastAudioDevice();
            wait([&] { return transport.plan_ready(); });
            trigger(5);
            timerCallback();
            const auto source = state.view.project->patterns.front().lanes.front().source;
            state.commit({AddSourceNote{source, {{150}, {60}, 65, 80}}});
            wait([&] { return transport.plan_ready(); });
            if (transport.parameter_preview()) throw std::runtime_error("New schedule inherited a preview");
            trigger(3);
            trigger(2);
            wait([&] { return !editor_session.dirty() && transport.plan_ready(); });
            transport.stop();
            state.history(false);
            state.history(false);
            state.history(false);
        });
        checkpoint("lifecycle", [&] {
            auto stale = editor_session;
            const auto other = state.view.project->tracks.back().instrument.type;
            state.commit({AssignInstrument{edited_track, other}});
            if (editor_session.phase) throw std::runtime_error("Replacement retained the wrong editor");
            stale.checkpoint();
            state.history(false);
            show_device_editor(edited_track);
            if (!editor_session.phase) throw std::runtime_error("Reassigned instrument could not reopen");
            const auto& pattern = state.view.project->patterns.front();
            state.commit({RemovePatternLane{pattern.id, pattern.lanes.front().id}, RemoveTrack{edited_track}});
            if (editor_session.phase) throw std::runtime_error("Removed track retained an editor");
            state.history(false);
            const auto native = state.view.project->tracks.back().id;
            state.commit({SetTrackMute{native, false}, SetTrackGain{native, -300}});
            const std::filesystem::path restored(folder.getChildFile("restored.kj").getFullPathName().toWideCharPointer());
            state.save(restored);
            const auto project = load_project(restored);
            ExportControl control;
            const auto output = select_wave_destination(restored.parent_path() / "mixed.wav");
            const auto result = kj::export_wave(project, {48'000, {}, true, &transport.domain()}, state.devices, output, false, control);
            if (result.channels != 2 || result.frames != 384000) throw std::runtime_error("Mixed export failed");
        });
        checkpoint("finish", [&] {
            show_device_editor(edited_track);
            const auto expired = editor_session;
            const auto destination = std::filesystem::path(folder.getChildFile("replacement.kj").getFullPathName().toWideCharPointer());
            state.replace(*state.view.project);
            expired.checkpoint();
            if (editor_session.phase || state.view.revision) throw std::runtime_error("Expired editor survived project replacement");
            state.save(destination);
            show_device_editor(edited_track);
            const std::filesystem::path target(folder.getChildFile("closing.wav").getFullPathName().toWideCharPointer());
            start_wave_export(select_wave_destination(target), true, false);
            if (!editor_session.phase || !active_export) throw std::runtime_error("Missing concurrent shutdown work");
            bool closed = false;
            const auto start = std::chrono::steady_clock::now();
            request_app_close([&] { closed = true; });
            wait([&] {
                MSG event{};
                while (PeekMessageW(&event, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&event);
                    DispatchMessageW(&event);
                }
                return closed;
            });
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
            metrics += transport.profile() + " Owner max us " + juce::String(transport.domain().longest_owner_us()) +
                ", peak retiring " + juce::String(static_cast<int>(transport.domain().peak_retiring())) +
                ", shutdown ms " + juce::String(static_cast<int>(elapsed.count()));
        });
        report.replaceWithText(metrics + "\nPASS blank-track editor, pattern rack, Piano Roll, mixer, independent candidate with editor open, pending checkpoint on save and cooperative close.\n" +
            juce::String(has_device ? "PASS device audition and playback." : "BLOCKED device audition and playback: no usable endpoint."));
        return 0;
    } catch (const std::exception& error) {
        report.replaceWithText("FAIL " + juce::String(error.what()));
        return 1;
    }
}
#endif
