#include "Workspace.hpp"

#include <iostream>

namespace kj::ui {
namespace {
juce::MouseEvent mouse(juce::Component& target, juce::Point<int> point, int clicks = 1,
                      juce::Point<int> down = {}, bool dragged = false) {
    auto source = juce::Desktop::getInstance().getMainMouseSource();
    return {source, point.toFloat(), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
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

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
} // namespace

bool Workspace::capture(const juce::File& folder, const juce::File& fixture) {
    try {
        require(folder.createDirectory().wasOk(), "Cannot create screenshot directory");
        setSize(1280, 800);
        require(image(*this, folder.getChildFile("empty-light-1280x800.png"), 1), "Empty screenshot failed");
        require(load(fixture), "Cannot load representative session");
        const auto& track = state.view.project->tracks.front();
        state.selection.choose(track.id, track.clips.front().id, false);
        state.selection.piano = true;
        state.selection.notes = {track.clips.front().notes.front().id, track.clips.front().notes[1].id};
        state.publish();
        require(image(*this, folder.getChildFile("workspace-light-1280x800.png"), 1), "Light screenshot failed");
        state.selection.notes = {track.clips.front().notes.front().id};
        state.publish();
        show_properties({280, getHeight() / 2});
        require(image(*this, folder.getChildFile("note-inspector-150pct.png"), 1.5f), "Inspector screenshot failed");
        close_properties();
        const auto y = roll.getHeight() - 5 - static_cast<int>(track.clips.front().notes.front().data.velocity) *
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
        folder.getChildFile("capture.txt").replaceWithText("PASS: JUCE Workspace components rendered offscreen.");
        return true;
    } catch (const std::exception& e) {
        folder.getChildFile("capture.txt").replaceWithText("FAIL: " + juce::String(e.what()));
        return false;
    }
}

bool Workspace::verify(const juce::File& folder) {
    try {
        const auto run = folder.getChildFile("run-" + juce::Uuid().toString());
        require(run.createDirectory().wasOk(), "Cannot create verification directory");
        setSize(1280, 800);
        dispatch(new_project);
        dispatch(add_track);
        const juce::Point<int> lane{header_width + 4, ruler_height + 12};
        arrangement.mouseDown(mouse(arrangement, lane, 2));
        require(state.view.project->tracks.front().clips.size() == 1, "Arrangement create failed");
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
        require(state.view.project->tracks.front().clips.front().notes.size() == 1, "Note create failed");
        const auto created = state.view.project->tracks.front().clips.front().notes.front();
        require(preview_pitch == created.data.pitch && state.view.revision == before_audition + 1,
                "A single click did not commit and audition the inserted note");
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

        auto changed = state.view.project->tracks.front().clips.front().notes.front();
        require(changed.id == created.id && changed.data.pitch + 1 == created.data.pitch &&
                changed.data.start.value > created.data.start.value, "Moved note identity or position is incorrect");
        const auto edge = juce::Point<int>{
            keyboard_width + static_cast<int>(roll.timeline.x(changed.data.start.value + changed.data.duration.value)) - 2,
            released.y - 3};
        roll.mouseDown(mouse(roll, edge));
        roll.mouseDrag(mouse(roll, edge.translated(47, 0), 1, edge, true));
        roll.mouseUp(mouse(roll, edge.translated(47, 0), 1, edge, true));
        auto resized = state.view.project->tracks.front().clips.front().notes.front();
        require(resized.data.duration.value > changed.data.duration.value, "Note resize failed");
        const int velocity_y = roll.getHeight() - 5 - static_cast<int>(resized.data.velocity) *
                               (velocity_height - 12) / 127;
        const juce::Point<int> velocity_point{keyboard_width + static_cast<int>(roll.timeline.x(resized.data.start.value)) + 1,
                                             velocity_y + 1};
        roll.mouseDown(mouse(roll, velocity_point));
        roll.mouseDrag(mouse(roll, velocity_point.translated(0, 12), 1, velocity_point, true));
        roll.mouseUp(mouse(roll, velocity_point.translated(0, 12), 1, velocity_point, true));
        auto edited = state.view.project->tracks.front().clips.front().notes.front();
        require(edited.data.velocity < resized.data.velocity, "Velocity drag failed");

        dispatch(duplicate);
        require(state.view.project->tracks.front().clips.front().notes.size() == 2, "Duplicate note failed");
        dispatch(undo);
        require(state.view.project->tracks.front().clips.front().notes.size() == 1, "Undo failed");
        dispatch(redo);
        require(state.view.project->tracks.front().clips.front().notes.size() == 2, "Redo failed");
        const auto clip_id = state.selection.clip;
        dispatch(add_track);
        const auto moved = juce::Point<int>{header_width + 56, ruler_height + arrangement.lane_height + 12};
        arrangement.mouseDown(mouse(arrangement, lane));
        const auto move_base = state.view.revision;
        arrangement.mouseDrag(mouse(arrangement, moved, 1, lane, true));
        arrangement.mouseUp(mouse(arrangement, moved, 1, lane, true));
        require(state.view.revision == move_base + 1, "Arrangement drag did not commit once");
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

        tempo.setText("132.5", false);
        tempo_entered();
        require(state.view.project->milli_bpm == 132'500, "Tempo entry failed");

        const auto target = run.getChildFile("desktop-roundtrip.kj");
        auto before = *state.view.project;
        const auto output_name = target.getFullPathName().toStdString();
        save_project_to(std::filesystem::path(std::u8string(output_name.begin(), output_name.end())));
        require(target.existsAsFile() && !state.dirty(), "Save failed or remained dirty");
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
                MidiClip clip{{stress.next_id++}, "Phrase", {c * bar}, {bar}, {}};
                for (int n = 0; n < 16; ++n) {
                    clip.notes.push_back({{stress.next_id++}, {{n * 240}, {180}, static_cast<unsigned>(48 + n), 84}});
                }
                track.clips.push_back(std::move(clip));
            }
            stress.tracks.push_back(std::move(track));
        }
        state.replace(std::move(stress));
        state.selection.choose(state.view.project->tracks.front().id, state.view.project->tracks.front().clips.front().id, false);
        state.publish();
        require(image(*this, run.getChildFile("large-project.png"), 1), "Stress project could not paint");
        folder.getChildFile("workflow.txt").replaceWithText("PASS: on-demand inspector, piano key audition and single-click note creation, cross-track clip move, clip and note resize, note and velocity gestures, cancel, undo/redo, tempo, save/reopen, WAV and 8192-note workspace paint. Artifacts: " + run.getFileName());
        return true;
    } catch (const std::exception& e) {
        std::cerr << "Desktop workflow: " << e.what() << '\n';
        folder.getChildFile("workflow.txt").replaceWithText("FAIL: " + juce::String(e.what()));
        return false;
    }
}

int Workspace::verify_device(const juce::File& folder) {
    if (!folder.createDirectory().wasOk()) return 1;
    auto log = folder.getChildFile("device.txt");
    Transport output(true);
    if (!output.open()) {
        log.replaceWithText("BLOCKED: " + output.error());
        return 2;
    }
    const Note tone{{3}, {{0}, {7680}, 69, 100}};
    const MidiClip clip{{2}, "Reference", {0}, {7680}, {tone}};
    const Track track{{1}, "Instrument", {clip}};
    auto project = std::make_shared<const Project>(Project{"Audio smoke", 120'000, 4, {track}});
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
        output.seek({1920});
        require(wait([&] { return output.position().value > 1970; }), "Device seek did not resume from requested tick");
        output.toggle(project);
        require(!output.running(), "Pause did not stop the transport");
        const auto paused = output.position();
        juce::Thread::sleep(50);
        require(!output.running() && paused == output.position(), "Paused playhead advanced");
        auto changed = std::make_shared<Project>(*project);
        changed->milli_bpm = 145'000;
        output.update(changed);
        output.toggle(changed);
        require(wait([&] { return output.position().value > paused.value + 60; }),
                "Playback did not resume after plan replacement");
        output.stop();
        require(!output.running() && output.position().value == 0, "Stop did not reset to project start");
        log.replaceWithText("PASS: " + output.device_text() +
            ". Hardware callback synthesized non-zero samples for piano audition and playback before muting output. Seek, pause, plan replacement and stop verified.");
        return 0;
    } catch (const std::exception& e) {
        log.replaceWithText("FAIL: " + juce::String(e.what()));
        return 1;
    }
}

} // namespace kj::ui
