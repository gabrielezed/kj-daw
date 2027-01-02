#include "Workspace.hpp"
#include "PhasePanel.hpp"
#include "AudioImport.hpp"
#include "AudioSettings.hpp"
#include "FolderSettings.hpp"
#include "MidiSettings.hpp"
#include "../core/FloatingWindow.hpp"
#include "../core/Paths.hpp"
#include "../core/Preferences.hpp"
#include <kj_build_identity.hpp>

#include <charconv>
#include <kj/atomic_file.hpp>
#include <kj/asset_media.hpp>
#include <kj/output_name.hpp>
#include <kj/playback.hpp>
#include <kj/song_versions.hpp>
#include <fstream>

namespace kj::ui {
namespace {
constexpr int menu_size = 27, transport_size = 52, header_size = 34, footer_size = 26;
constexpr int export_row_size = 34;

juce::File output_file(const juce::File& selected, const char* extension) {
    if (selected.hasFileExtension(extension)) return selected;
    if (selected.getFileExtension().isNotEmpty())
        throw Error(ErrorCode::invalid, std::string("Choose a .") + extension + " file.");
    const auto candidate = selected.withFileExtension(extension);
    if (candidate.exists())
        throw Error(ErrorCode::io, "The file with the added extension exists. Select it explicitly to overwrite.");
    return candidate;
}

void publish_outcome(WaveExportTask& task) {
    task.result = task.outcome.result;
    task.tracks = std::move(task.outcome.tracks);
    task.versions = std::move(task.outcome.versions);
    task.error_code = task.outcome.error_code;
    task.error = task.outcome.error;
    task.state = task.outcome.state;
}

void label(juce::Label& l, juce::String title, float size, bool bold = false) {
    l.setTitle(title);
    l.setFont(font(size, bold));
    l.setText(std::move(title), juce::dontSendNotification);
}
} // namespace

Workspace::Workspace(const DeviceCatalog& catalog, juce::PropertiesFile* settings, bool silent_audio)
    : preferences(settings), state(catalog), transport(catalog, silent_audio),
      arrangement(state, theme), roll(state, theme),
      inspector(state, theme), menu(this),
      arrange_scroll(arrangement.timeline, arrangement), roll_scroll(roll.timeline, roll) {
    if (!silent_audio) transport.midi.start(preferences);
    if (preferences) {
        if (!silent_audio) transport.device_state = preferences->getXmlValue("audioDevice");
        show_mixer = stored_flag(*preferences, "mixing", false);
        browser_width = stored_int(*preferences, "browserWidth", browser_width, 248, 420);
        rack_height = stored_int(*preferences, "rackHeight", rack_height, 210, 1200);
        const auto browser = stored_int(*preferences, "browser", 0, 0, 4);
        show_assets = browser == 2;
        show_instruments = browser == 3;
        show_library = browser == 4;
        dark = stored_flag(*preferences, "darkTheme", true);
        show_piano = stored_flag(*preferences, "piano", true);
        lower_height = stored_int(*preferences, "editorHeight", lower_height, 202, 8192);
        dock_mixer = stored_flag(*preferences, "mixerDocked", false);
        dock_height = stored_int(*preferences, "mixerDockHeight", dock_height, 220, 8192);
        transport.follow_automation(stored_flag(*preferences, "previewAutomation", false));
        transport.metronome = stored_flag(*preferences, "metronome", false);
        transport.set_multicore_enabled(stored_flag(*preferences, "multicorePlayback", false));
        autosave_minutes = stored_int(*preferences, "autosaveMinutes", default_autosave_minutes, 0, 60);
    }
    setWantsKeyboardFocus(true);
    setLookAndFeel(&theme);
    for (juce::Component* component : std::initializer_list<juce::Component*>{
         &menu, &arrangement, &roll, &splitter, &start_button, &end_button, &play_button, &stop_button, &take_button, &click_button, &punch_button, &loop_button, &add_button,
         &arrange_zoom_in, &arrange_zoom_out, &roll_zoom_in, &roll_zoom_out, &keys_button, &record_button,
         &piano_button, &patterns_button, &assets_button, &library_button, &conductor_button, &audio_button, &snap, &tool, &lane_height,
         &key_tonic, &key_scale, &position, &elapsed, &effective_tempo, &meter, &arrange_scroll, &roll_scroll,
         &arrange_title, &context, &key_status, &status, &device_label}) addAndMakeVisible(component);
    for (auto* button : {&production_button, &mixing, &instruments_button, &rack_button, &notes_button})
        addAndMakeVisible(button);
    addChildComponent(divider);
    addChildComponent(dock_splitter);
    addAndMakeVisible(layout_choice);
    layout_choice.setTitle("Workspace layout");
    layout_choice.setTooltip("Workspace layout preset");
    layout_choice.addItem("Producer", 1);
    layout_choice.addItem("Sound Engineer", 2);
    layout_choice.setTextWhenNothingSelected("Layout");
    layout_choice.onChange = [this] {
        const auto id = layout_choice.getSelectedId();
        if (id == 1) dispatch(layout_producer);
        else if (id == 2) dispatch(layout_engineer);
    };
    if (preferences) layout_choice.setSelectedId(stored_int(*preferences, "workspaceLayout", 0, 0, 2), juce::dontSendNotification);
    addChildComponent(instruments.list);
    addAndMakeVisible(project_title);
    addAndMakeVisible(playback_target);
    label(project_title, "", 15, true);
    project_title.setTitle("Project");
    addAndMakeVisible(song_switch);
    song_switch.choose = [this](const std::string& name) { select_variant(name); };
    song_switch.create = [this] { try_variant(); };
    song_switch.show_all = [this] { dispatch(versions_view); };
    song_switch.rename = [this](const std::string& name) {
        ask_text(*this, theme, "Rename Variant", {}, "Name", juce::String::fromUTF8(name.c_str()), [this, name](const std::string& to) {
            if (!to.empty() && to != name) version_action([&](ProjectStorage&) { state.rename_variant(name, to); });
        });
    };
    notes_button.setTitle("Toggle contextual Piano Roll");
    playback_target.setDescription("Active playback target");
    label(playback_target, "SONG", 12, true);
    production_button.onClick = [this] { if (show_mixer) dispatch(mixer_view); };
    mixing.onClick = [this] { if (!show_mixer) dispatch(mixer_view); };
    rack_button.onClick = [this] { dispatch(channel_rack); };
    notes_button.onClick = [this] { dispatch(piano_view); };
    instruments_button.onClick = [this] {
        show_patterns = show_assets = show_library = false;
        show_instruments = !show_instruments;
        instruments.list.updateContent();
        resized();
    };
    addChildComponent(patterns);
    addChildComponent(rack_window);
    rack_window.setContentNonOwned(&rack, false);
    rack_window.setDraggable(true);
    rack_window.dismiss = [this] { dispatch(channel_rack); };
    addChildComponent(track_name);
    arrangement.create_track = [this](TrackId parent, int y) { name_track(parent, y); };
    play_button.setComponentID("transport-play");
    stop_button.setComponentID("transport-stop");
    take_button.setComponentID("transport-record");
    click_button.setComponentID("transport-click");
    take_button.onClick = [this] { dispatch(record_audio); };
    click_button.onClick = [this] { dispatch(metronome_click); };
    punch_button.setComponentID("transport-punch");
    loop_button.setComponentID("transport-loop");
    punch_button.onClick = [this] { dispatch(punch_recording); };
    loop_button.onClick = [this] { dispatch(loop_recording); };
    punch_button.setTitle("Punch recording");
    loop_button.setTitle("Loop recording");
    punch_button.warns = loop_button.warns = true;
    click_button.setTitle("Metronome");
    click_button.setTooltip("Metronome. It is not recorded and not exported");
    arrangement.arm_track = [this](TrackId track, bool list, juce::Component& at) { arm_track(track, list, at); };
    arrangement.input_level = [this](unsigned input) { return transport.input_level(input); };
    start_button.setComponentID("transport-start");
    end_button.setComponentID("transport-end");
    start_button.setTitle("Go to start");
    start_button.setTooltip("Go to start  (Home)");
    end_button.setTitle("Go to end");
    end_button.setTooltip("Go to end  (End)");
    addChildComponent(assets);
    addChildComponent(mixer);
    addChildComponent(export_status);
    addChildComponent(export_progress);
    addChildComponent(export_cancel);
#ifdef _WIN32
    notifications.enable(!preferences || stored_flag(*preferences, "systemNotifications", true));
    addChildComponent(script_stop);
    script_stop.setComponentID("script-stop");
    script_stop.setTooltip("An agent is running a script on a copy of this project. Stop it without changing anything.");
    script_stop.onClick = [this] { live.stop_script(); };
    for (auto* part : std::initializer_list<juce::Component*>{&editor_wait, &editor_wait_apply, &editor_wait_close}) addChildComponent(*part);
    editor_wait.setComponentID("editor-wait");
    editor_wait.setJustificationType(juce::Justification::centredLeft);
    editor_wait_apply.setComponentID("editor-wait-apply");
    editor_wait_apply.setTooltip("Put the changes of this plug-in window into the project, so the agent can go on.");
    editor_wait_apply.onClick = [this] { settle_editors(false); };
    editor_wait_close.setComponentID("editor-wait-close");
    editor_wait_close.setTooltip("Close this plug-in window. KJ keeps its changes when the plug-in answers, and asks you before it discards any.");
    editor_wait_close.onClick = [this] { settle_editors(true); };
    addChildComponent(live_request);
    live_request.setComponentID("live-request");
    live_request.setTitle("Pending local access request");
    live_request.setTooltip("An application is waiting for your answer. Click to review the request.");
    live_request.setToggleState(true, juce::dontSendNotification);
    live_request.onClick = [this] {
        dispatch(live.pending() ? live_review : live.pending_import() ? live_review_import : live_review_file);
    };
    live.file_actions.save = [this](const std::filesystem::path& path, bool create_only) {
        state.save(path, create_only);
        report("Saved  /  " + juce_path(path).getFileName(), false);
    };
    live.file_actions.export_wave = [this](WaveDestination destination, std::shared_ptr<const Project> project,
                                           RenderConfig config, bool replace, const WaveExportOptions& options) {
        return run_wave_export(std::move(destination), std::move(project), config, replace, options);
    };
    live.file_actions.export_tracks = [this](const std::filesystem::path& folder, std::shared_ptr<const Project> project,
                                             RenderConfig config, const TrackExportOptions& options) {
        return run_track_export(folder, std::move(project), config, options);
    };
    live.file_actions.export_versions = [this](const std::filesystem::path& folder, std::shared_ptr<const Project> project,
                                               RenderConfig config, const std::vector<VariantId>& variants, const WaveExportOptions& options) {
        return run_version_export(folder, std::move(project), config, variants, options);
    };
    live.file_actions.render_audio = [this](std::shared_ptr<const Project> project, ChannelRenderRequest request, RenderPlacement placement) {
        return run_audio_render(std::move(project), std::move(request), std::move(placement), true);
    };
    live.file_actions.exporting = [this] { return export_busy; };
    live.file_actions.projects_folder = [this] { return file_path(projects_folder()); };
#endif
    export_status.setTitle("Export status");
    export_progress.setTitle("Export progress");
    export_cancel.onClick = [this] { cancel_wave_export(); };
    addChildComponent(compare_bar);
    tray = std::make_unique<VariantTray>(arrangement, state, theme);
    addChildComponent(*tray);
    tray->close = [this] {
        tray_open = false;
        resized();
    };
    arrangement.open_versions = [this](const VariantPlace& place) {
        if (tray->isVisible() && tray->place() == place) tray->close();
        else show_versions_of(place);
    };
    arrangement.place_changed = [this] {
        if (const auto place = arrangement.versions_here(); place && tray->isVisible()) tray->show(*place);
    };
    compare_bar.hear = [this](std::size_t side) { hear_mix(side); };
    compare_bar.set_match = [this](bool match) { match_mixes(match); };
    compare_bar.render_again = [this] {
        if (!comparison) return;
        const auto task = comparison->task;
        if (task->kept) return compare_kept(*task->kept);
        try { compare(*task->choice, juce::String::fromUTF8(task->mixes[0].name.c_str()), juce::String::fromUTF8(task->mixes[1].name.c_str())); }
        catch (const std::exception& e) { report(error_text(e)); }
    };
    compare_bar.keep = [this] { stop_comparing(true); };
    compare_bar.finish = [this] {
        stop_comparing();
        report("Comparison closed  /  Playing the song", false);
    };
    mixer.keep_audio = [this](VariantId variant) { keep_audio(variant); };
    mixer.hear_kept = [this](VariantId variant) { hear_kept(variant); };
    mixer.compare = arrangement.compare = [this](const Command& choice, const juce::String& now, const juce::String& other) {
        try { compare(choice, now, other); }
        catch (const std::exception& e) { report(error_text(e)); }
    };

    play_button.onClick = [this] { dispatch(play); };
    stop_button.onClick = [this] { dispatch(stop); };
    start_button.onClick = [this] { dispatch(go_start); };
    end_button.onClick = [this] { dispatch(go_end); };
    add_button.onClick = [this] { name_track({}, ruler_height); };
    piano_button.onClick = [this] { dispatch(piano_view); };
    patterns_button.onClick = [this] { dispatch(pattern_library); };
    assets_button.onClick = [this] { dispatch(assets_view); };
    library_button.onClick = [this] { dispatch(library_view); };
    conductor_button.onClick = [this] { dispatch(conductor_view); };
    audio_button.onClick = [this] { dispatch(devices); };
    arrange_zoom_in.onClick = [this] { arrangement.zoom_at_cursor(1.3); };
    arrange_zoom_out.onClick = [this] { arrangement.zoom_at_cursor(1 / 1.3); };
    roll_zoom_in.onClick = [this] { roll.zoom_at_cursor(1.3); };
    roll_zoom_out.onClick = [this] { roll.zoom_at_cursor(1 / 1.3); };
    keys_button.onClick = [this] { dispatch(typing_keys); };
    record_button.onClick = [this] { dispatch(record_keys); };
    record_button.setTitle("Step input");
    record_button.setTooltip("Step input (Ctrl+E). For live notes use Audio > Record MIDI");
    record_button.setWantsKeyboardFocus(false);

    arrange_zoom_out.setTitle("Zoom arrangement out"); arrange_zoom_in.setTitle("Zoom arrangement in");
    roll_zoom_out.setTitle("Zoom piano roll out"); roll_zoom_in.setTitle("Zoom piano roll in");
    snap.setTitle("Snap resolution");
    snap.addItem("Snap 1/16", 1); snap.addItem("Snap 1/8", 2);
    snap.addItem("Snap 1/4", 3); snap.addItem("Snap Bar", 4); snap.addItem("Snap Off", 5);
    snap.addItem("Snap 1/16T", 6); snap.addItem("Snap 1/8T", 7);
    snap.setSelectedId(1, juce::dontSendNotification);
    snap.onChange = [this] {
        constexpr std::array<std::int64_t, 7> choices{ticks_per_quarter / 4, ticks_per_quarter / 2,
                                                     ticks_per_quarter, bar, 0, ticks_per_quarter / 6,
                                                     ticks_per_quarter / 3};
        const auto id = std::clamp(snap.getSelectedId(), 1, static_cast<int>(choices.size()));
        if (id != 5) snap_restore = id;
        arrangement.snap = roll.snap = choices[static_cast<std::size_t>(id - 1)];
        arrangement.snap_bars = id == 4;
        if (preferences) {
            preferences->setValue("snap", id);
            preferences->setValue("snapRestore", snap_restore);
        }
        arrangement.repaint();
        roll.repaint();
    };
    key_tonic.setTitle("Piano roll key");
    key_tonic.setTooltip("Highlight notes that sound outside the chosen key (does not change the project)");
    key_tonic.addItem("Key Off", 1);
    for (std::size_t idx = 0; idx < key_tonic_names.size(); ++idx)
        key_tonic.addItem("Key " + juce::String(key_tonic_names[idx].data(), key_tonic_names[idx].size()), static_cast<int>(idx + 2));
    key_tonic.setSelectedId(1, juce::dontSendNotification);
    key_tonic.onChange = [this] {
        const auto id = std::clamp(key_tonic.getSelectedId(), 1, 13);
        if (preferences) preferences->setValue("pianoKeyTonic", id);
        sync_piano_key_check();
        resized();
    };
    key_scale.setTitle("Piano roll scale");
    key_scale.setTooltip("Scale used for the Piano Roll key check");
    for (std::size_t idx = 0; idx < key_scales.size(); ++idx)
        key_scale.addItem(juce::String(key_scales[idx].label.data(), key_scales[idx].label.size()), static_cast<int>(idx + 1));
    key_scale.setSelectedId(1, juce::dontSendNotification);
    key_scale.onChange = [this] {
        const auto id = std::clamp(key_scale.getSelectedId(), 1, static_cast<int>(key_scales.size()));
        if (preferences) preferences->setValue("pianoKeyScale", id);
        sync_piano_key_check();
    };
    key_status.setFont(font(12, true));
    key_status.setMinimumHorizontalScale(0.85f);
    tool.setTitle("Arrangement tool");
    tool.addItem("Select", 1); tool.addItem("Draw", 2);
    tool.setSelectedId(1, juce::dontSendNotification);
    tool.onChange = [this] { arrangement.draw = tool.getSelectedId() == 2; };

    lane_height.setTitle("Track height");
    lane_height.addItem("Compact", 1); lane_height.addItem("Standard", 2); lane_height.addItem("Tall", 3);
    lane_height.setSelectedId(2, juce::dontSendNotification);
    lane_height.onChange = [this] {
        constexpr std::array heights{32, 48, 72};
        arrangement.lane_height = heights[static_cast<std::size_t>(std::clamp(lane_height.getSelectedId(), 1, 3) - 1)];
        arrangement.viewport_changed();
    arrange_scroll.sync(arrangement.getWidth() - header_width, layout_end);
    if (show_piano) roll_scroll.sync(roll.getWidth() - keyboard_width, clip_end);
    };

    label(position, "1.1.1", 21, true);
    position.setTitle("Musical position");
    label(elapsed, "0:00.000", 16);
    elapsed.setTitle("Elapsed time");
    label(effective_tempo, "120 BPM", 15, true);
    effective_tempo.setTitle("BPM at playhead");
    effective_tempo.setTooltip("Double-click to edit the active tempo point. While a pattern loops, sets the tempo you hear it at");
    effective_tempo.setEditable(false, true, false);
    effective_tempo.onEditorShow = [this] {
        // While a pattern loops the field sets the tempo to hear it at, not a tempo point of the project.
        tempo_edit_loop = transport.pattern_context();
        if (const auto& loop = transport.loop_tempo()) tempo_point = {{}, {}, loop->milli_bpm};
        else {
            const auto& points = state.view.project->tempos;
            tempo_point = *std::prev(std::ranges::upper_bound(points, transport.position(), {}, &TempoPoint::start));
            tempo_edit_base = state.view.revision;
        }
        auto& editor = *effective_tempo.getCurrentTextEditor();
        editor.setInputRestrictions(7, "0123456789.,");
        editor.setJustification(juce::Justification::centred);
        editor.setText(juce::String(tempo_point.milli_bpm / 1000.0, tempo_point.milli_bpm % 1000 ? 3 : 0), false);
        editor.selectAll();
    };
    effective_tempo.onTextChange = [this] { tempo_entered(); };
    label(meter, "4/4", 14, true);
    meter.setTitle("Time signature at playhead");
    label(arrange_title, "TIMELINE", 12, true);
    label(context, "", 12);
    label(status, "", 12);
    label(device_label, "Audio inactive", 12);
    state.changed = [this] { refresh(); };
    state.sounds_missing = [this](const std::vector<std::string>& names) {
        juce::StringArray list;
        for (const auto& name : names) list.add(juce::String::fromUTF8(name.c_str()));
        report("Settings applied, but your library no longer has the sound  /  " + list.joinIntoString(", "));
    };
    state.history_changed = [this] { refresh_versions(); };
    state.music_changing = [this](bool begins) {
        if (begins) {
            if (transport.recording() || pending_midi) throw Error(ErrorCode::conflict, "Stop recording before changing the music");
            rack.cancel(); roll.cancel(); arrangement.cancel();
        }
        transport.expect_version(begins);
    };
    state.music_changed = [this] {
        load_project_plugins(false);
        refresh_versions();
    };
    state.history_busy = [this] {
        return asset_busy || export_busy || applying_device || applying_fx || (fx_session.phase && fx_session.phase() != EditorPhase::failed) || state.editor_pending();
    };
    arrangement.render_audio = [this](TrackId track, bool items) { show_audio_render(track.value, items); };
    arrangement.show_relations = [this] { show_relations(); };
    arrangement.report = roll.report = inspector.report = [this](const juce::String& error) { report(error); };
    instrument_editor.report = arrangement.report;
    arrangement.notice = [this](const juce::String& text) { report(text, false); };
    instrument_editor.midi_outputs = [this] {
        std::vector<MidiOutputRoute> result;
        for (const auto& port : transport.midi.outputs.rows)
            if (port.connected) result.push_back({port.id, port.name});
        return result;
    };
    instrument_editor.midi_inputs = [this] {
        std::vector<MidiRoute> result;
        for (const auto& port : transport.midi.rows)
            if (port.connected) result.push_back({port.id, port.name});
        return result;
    };
    instrument_editor.audition = [this](TrackId track) { audition_note(60, 100, track); };
    instrument_editor.play = [this](TrackId track, unsigned velocity) { audition_note(60, velocity, track); };
    instrument_editor.hear = [this](TrackId track, std::string_view parameter, const ParameterValue* value) {
        if (value) transport.deliver(track, *state.view.project, parameter, *value);
        else transport.cancel_parameter_preview();
    };
    state.editor_pending = [this] {
        return (editor_session.dirty && editor_session.dirty()) || (fx_session.dirty && fx_session.dirty());
    };
    state.editors = [this] {
        std::vector<EditorRecord> result;
        if (editor_session.phase)
            result.push_back({edited_track.value, 0, editor_base.type, editor_session.phase(), editor_session.dirty()});
        if (fx_session.phase)
            result.push_back({fx_owner, fx_slot.value, fx_base.type, fx_session.phase(), fx_session.dirty()});
        return result;
    };
    state.pending_editors = [this] {
        std::vector<EditorRecord> result;
        if (!applying_device) if (auto editor = pending_editor(false)) result.push_back(std::move(*editor));
        if (!applying_fx) if (auto editor = pending_editor(true)) result.push_back(std::move(*editor));
        return result;
    };
    state.apply_editors = [this] { return synchronize_device(false); };
    state.check_edit = [this](std::span<const Command> commands) {
        if (!editor_session.phase && !fx_session.phase) return;
        bool instrument{}, effect{};
        for (const auto& command : commands) {
            std::visit([&]<class T>(const T& change) {
                if constexpr (std::is_same_v<T, RemoveTrack> || std::is_same_v<T, AssignInstrument> ||
                              std::is_same_v<T, SetDeviceParameter> || std::is_same_v<T, CheckpointDeviceState> ||
                              std::is_same_v<T, InvokeDeviceOperation> || std::is_same_v<T, ApplyDevicePreset> || std::is_same_v<T, ResetDeviceParameters> || std::is_same_v<T, BindDeviceAudio> ||
                              std::is_same_v<T, SetDeviceLabel>)
                    instrument |= change.track == edited_track;
                if constexpr (std::is_same_v<T, RemoveTrack>) effect |= change.track.value == fx_owner;
                if constexpr (std::is_same_v<T, RemoveGroup>) effect |= change.group.value == fx_owner;
                if constexpr (std::is_same_v<T, RemoveInsert> || std::is_same_v<T, SetInsertParameter> ||
                              std::is_same_v<T, InvokeInsertOperation> || std::is_same_v<T, ApplyInsertPreset> || std::is_same_v<T, CheckpointInsertState> || std::is_same_v<T, BindInsertAudio> ||
                              std::is_same_v<T, SetInsertLabel>)
                    effect |= change.channel == fx_owner && change.slot == fx_slot;
                if constexpr (std::is_same_v<T, SendSoundSettings>) {
                    instrument |= change.channel == edited_track.value;
                    effect |= change.channel == fx_owner;
                }
                // Another sound takes the place of the devices of these channels, or of all of them.
                if constexpr (std::is_same_v<T, TrySound> || std::is_same_v<T, SelectSound>) {
                    const auto covers = [&](std::uint64_t channel) {
                        return change.channels.empty() || std::ranges::find(change.channels, channel) != change.channels.end();
                    };
                    instrument |= covers(edited_track.value);
                    effect |= covers(fx_owner);
                }
            }, command);
        }
        std::vector<EditorRecord> pending;
        if (instrument && !applying_device) if (auto editor = pending_editor(false)) pending.push_back(std::move(*editor));
        if (effect && !applying_fx) if (auto editor = pending_editor(true)) pending.push_back(std::move(*editor));
        if (!pending.empty()) state.refuse_editors(std::move(pending));
    };
    mixer.report = arrangement.report;
    mixer.send_changes = [this](const Mixer::SoundPlace& place) { show_send_changes(place); };
    mixer.notice = arrangement.notice;
    mixer.show_automation = [this](std::uint64_t channel) {
        show_mixer = false;
        resized();
        arrangement.reveal_automation(channel);
    };
    mixer.preview = [this](const Command* command) {
        if (comparison) return; // The renders play, and a fader is not heard in them.
        if (command) transport.preview_level(*command);
        else transport.end_level_preview();
    };
    mixer.edit_instrument = [this](TrackId track) { show_instrument(track); };
    mixer.open_fx = arrangement.open_fx = [this](std::uint64_t channel) { show_fx(channel); };
    fx_chain.timing = [this](std::uint64_t owner, SlotId slot) {
        const auto timing = transport.effect_timing(*state.view.project, owner, slot);
        if (!timing) return juce::String("FX timing unavailable  /  ") + transport.preparation_status();
        return juce::String("Prepared delay (samples)   Insert ") + juce::String(static_cast<juce::int64>(timing->insert)) +
               "   Chain " + juce::String(static_cast<juce::int64>(timing->chain)) + "   PDC " +
               juce::String(static_cast<juce::int64>(transport.latency_status().latency));
    };
    fx_chain.hosting = [this] { return transport.hosting(*state.view.project); };
    fx_chain.restart = [this](const HostingRecord& record) {
        try {
            if (!transport.restart_device(state.view.project, record.channel, record.slot, record.type, record.generation))
                report("The device has changed or is busy. Check its current status.");
        } catch (const std::exception& e) { report(error_text(e)); }
    };
    fx_chain.load = [this](std::uint64_t owner, SlotId slot) { return transport.load(owner, slot); };
    instrument_editor.restart = fx_chain.restart;
    fx_chain.apply = [this](Command command, Revision base) {
        try { state.commit(std::span(&command, 1), base); }
        catch (const std::exception& e) { report(error_text(e)); }
        refresh();
    };
    for (auto* panel : {&chain_panel, &effect_panel, &instrument_panel}) {
        addChildComponent(*panel);
        panel->room = [this] { return panel_room(); };
    }
    chain_panel.show(fx_chain);
    chain_panel.dismissed = [this] {
        close_chain();
        if (effect_panel.isVisible()) effect_panel.toFront(true);
    };
    effect_panel.dismissed = [this] {
        close_fx_editor();
        if (chain_panel.isVisible()) fx_chain.grabKeyboardFocus();
    };
    instrument_panel.show(instrument_editor);
    instrument_panel.set_tools(instrument_editor.title_tools());
    instrument_editor.titled = [this](const juce::String& title, bool fault) { instrument_panel.set_title(title, fault); };
    instrument_panel.dismissed = [this] { close_instrument(); };
    addChildComponent(drop_hint);
    fx_chain.open_editor = [this](std::uint64_t channel, SlotId slot) { show_fx_editor(channel, slot); };
    fx_chain.has_editor = [this](std::string_view type) {
        const auto* provider = state.devices.processor_effect(type);
        return provider && ((editor_available && editor_factory && editor_available(provider)) || !provider->sparse_parameters);
    };
    fx_chain.scan = [this] { if (plugin_host.rescan) plugin_host.rescan(); else report("Plug-in scanning is not available in this build"); };
    fx_chain.report = [this](const juce::String& error) { report(error); };
    fx_chain.notify = instrument_editor.notify = [this](const juce::String& text) { report(text, false); };
    arrangement.properties = [this](juce::Point<int> p) { show_properties(getLocalPoint(&arrangement, p)); };
    roll.properties = [this](juce::Point<int> p) { show_properties(getLocalPoint(&roll, p)); };
    inspector.dismiss = [this] { if (properties_popup) properties_popup->dismiss(); };
    roll.modes_changed = [this] {
        const bool switched = keys_button.getToggleState() != roll.typing_keyboard;
        record_button.setToggleState(roll.recording, juce::dontSendNotification);
        show_keys();
        if (roll.typing_keyboard) transport.arm_typing();
        if (roll.recording) report("Step input from " + pitch_name(roll.keyboard_base), false);
        else if (switched) report(roll.typing_keyboard ? "Instrument mode on: the computer keyboard plays the selected track"
                                                       : "Instrument mode off", false);
    };
    show_keys();
    key_watch.pressed = [this](const juce::KeyPress& key) { return !state.opening && roll.typing_key(key); };
    key_watch.left = [this] { roll.release_all_keys(true); };
    roll.live_key = [this](unsigned pitch, unsigned velocity) {
        if (velocity && !played_track()) {
            const auto& tracks = state.view.project->tracks;
            const auto found = std::ranges::find(tracks, state.selection.track, &Track::id);
            report(found == tracks.end() ? juce::String("Select a track to play it with the computer keyboard")
                                         : juce::String(found->name) + " has no instrument to play", false);
            return;
        }
        if (velocity && transport.midi_pass() && (!transport.running() || transport.counting()))
            report("Key not recorded. Wait for MIDI REC.");
        transport.play_key(pitch, velocity, state.view.project, state.selection.track);
    };
    roll.audition = [this](unsigned pitch, unsigned velocity) {
        const auto target = state.selection.editing(*state.view.project);
        audition_note(pitch, velocity, target.track ? target.track->id : TrackId{});
    };
    arrangement.seek = roll.seek = [this](Tick tick) {
        if (transport.pattern_context().value != 0) { transport.stop(); transport.update(state.view.project); }
        transport.seek(tick);
        timerCallback();
    };
    arrangement.pianoOpened = [this] {
        show_piano = true;
        show_mixer = false;
        resized();
        if (roll.isVisible()) roll.grabKeyboardFocus();
    };
    patterns.opened = [this](bool inspect, juce::Point<int> anchor) {
        arrangement.pianoOpened();
        if (inspect) show_properties(getLocalPoint(nullptr, anchor));
    };
    patterns.report = arrangement.report;
    arrangement.rackOpened = [this] { show_channel_rack(); };
    arrangement.split = [this] { dispatch(split_items); };
    arrangement.placePattern = [this](Tick tick) { rack.place_at(tick); };
    rack.report = arrangement.report;
    rack.piano_opened = arrangement.pianoOpened;
    rack.edit_instrument = [this](TrackId track) { show_instrument(track); };
    rack.hear = [this](const DeviceState& instrument) {
        if (!transport.audition(60, 100, instrument, state.view.project.get()) && transport.error().isNotEmpty()) report(transport.error());
    };
    rack.audition = [this](unsigned pitch, unsigned velocity, TrackId track) { audition_note(pitch, velocity, track); };
    rack.loop_pattern = [this](PatternId id, std::optional<unsigned> tempo) {
        const auto result = transport.loop_pattern(id, state.view.project, tempo);
        if (result != TransportError::none)
            report(transport.error().isNotEmpty() ? transport.error() : "Select a playable pattern and audio output.");
        timerCallback();
    };
    rack.placement_tick = [this] { return Tick{arrangement.snapped(arrangement.playhead.value)}; };

    assets.report = arrangement.report;
    assets.choose_files = [this](AudioAssetId restore) { choose_assets(restore); };
    assets.place_audio = [this](const AudioAsset& asset) {
        try {
            const auto base = state.view.revision;
            std::vector<Command> commands{AddTrack{asset.name}};
            const TrackId id{state.preview(commands, base, 1).created.front()};
            commands.emplace_back(RemoveInstrument{id});
            commands.emplace_back(SetTrackAudio{id, asset.id, transport.position()});
            state.commit(commands, base);
            select_track(id);
        } catch (const std::exception& e) { report(error_text(e)); }
    };
    assets.preview_audio = [this](const AudioAsset& asset) {
        audition_track.reset();
        if (!transport.audition_asset(asset) && transport.error().isNotEmpty()) report(transport.error());
    };
    arrangement.item_sound = {
        [this](const AudioAsset& asset, const AssetAudition& request) {
            audition_track.reset();
            transport.pause();
            if (transport.audition_asset(asset, request)) return true;
            if (transport.error().isNotEmpty()) report(transport.error());
            return false;
        },
        [this](std::shared_ptr<const Project> version, TickRange range) {
            audition_track.reset();
            if (transport.audition_project(std::move(version), range)) return true;
            if (transport.error().isNotEmpty()) report(transport.error());
            return false;
        },
        [this] { return transport.auditioning(); },
        [this] { transport.cancel_audition(); },
        [this](Tick tick) {
            transport.seek(tick);
            timerCallback();
        },
        &transport.domain(), mixer.preview};
    patterns.placement_tick = [this] {
        return Tick{arrangement.snapped(transport.position().value)};
    };
    splitter.moved = [this](int dy) {
        lower_height = std::clamp(lower_height - dy, 202, std::max(202, getHeight() - 300));
        resized();
    };
    dock_splitter.moved = [this](int dy) {
        dock_height = std::clamp(dock_height - dy, 220, std::max(220, getHeight() - 260));
        resized();
    };
    if (preferences) {
        snap_restore = stored_int(*preferences, "snapRestore", 1, 1, 7);
        if (snap_restore == 5) snap_restore = 1;
        snap.setSelectedId(stored_int(*preferences, "snap", 1, 1, 7), juce::dontSendNotification);
        key_tonic.setSelectedId(stored_int(*preferences, "pianoKeyTonic", 1, 1, 13), juce::dontSendNotification);
        key_scale.setSelectedId(stored_int(*preferences, "pianoKeyScale", 1, 1, static_cast<int>(key_scales.size())), juce::dontSendNotification);
        tool.setSelectedId(stored_int(*preferences, "tool", 1, 1, 2), juce::dontSendNotification);
        lane_height.setSelectedId(stored_int(*preferences, "laneHeight", 2, 1, 3), juce::dontSendNotification);
        render_settings.load(*preferences);
        snap.onChange();
        tool.onChange();
        lane_height.onChange();
    }
    change_theme();
    refresh();
    startTimerHz(30);
}

Workspace::~Workspace() {
    key_mapping.stop();
    if (arrangement.item_panel) arrangement.item_panel->close();
    plugin_job.request_stop();
    if (open_job.joinable()) open_job.join();
    if (plugin_job.joinable()) plugin_job.join();
    settings_panel = nullptr;
    settings_window.reset();
    versions_window.reset();
    relations_window.reset();
    phase_window.reset();
    send_window.reset();
    recovery_window.reset();
    render_view.reset();
    audio_render_view.reset();
    close_fx_editor();
    close_device_editor();
    stopTimer();
    close_instrument();
    if (preferences) {
        preferences->setValue("mixing", show_mixer);
        preferences->setValue("browserWidth", browser_width);
        preferences->setValue("rackHeight", rack_window.getHeight() ? rack_window.getHeight() : rack_height);
        preferences->setValue("browser", show_assets ? 2 : show_instruments ? 3 : show_library ? 4 : 0);
        preferences->setValue("piano", show_piano);
        preferences->setValue("editorHeight", lower_height);
        preferences->setValue("mixerDocked", dock_mixer);
        preferences->setValue("mixerDockHeight", dock_height);
        preferences->setValue("workspaceLayout", layout_choice.getSelectedId());
        preferences->setValue("snap", snap.getSelectedId());
        preferences->setValue("snapRestore", snap_restore);
        preferences->setValue("pianoKeyTonic", key_tonic.getSelectedId());
        preferences->setValue("pianoKeyScale", key_scale.getSelectedId());
        preferences->setValue("tool", tool.getSelectedId());
        preferences->setValue("laneHeight", lane_height.getSelectedId());
        render_settings.save(*preferences);
        preferences->removeValue("openingAtStart"); // KJ was closed, it did not fail.
        if (transport.attempted_open()) remember_audio_device();
        preferences->saveIfNeeded();
    }
    if (active_export) active_export->control.cancel();
    if (active_render) active_render->stop.request_stop();
    if (export_job.joinable()) export_job.join();
    asset_job.request_stop();
    if (asset_job.joinable()) asset_job.join();
    if (take_job.joinable()) take_job.join();
    // The musician saved the project or chose not to, so its takes are no longer needed. Others wait for the next start.
    for (const auto& kept : kept_takes) {
        std::error_code ignored;
        std::filesystem::remove(kept.file, ignored);
    }
    menu.setModel(nullptr);
    setLookAndFeel(nullptr);
}

void Workspace::paint(juce::Graphics& g) {
    g.fillAll(theme.colors.backdrop);
    g.setColour(theme.colors.panel);
    const int rail = getHeight() - footer_size - transport_size;
    g.fillRect(0, rail, getWidth(), transport_size);
    g.setColour(theme.colors.line);
    g.drawHorizontalLine(rail, 0, static_cast<float>(getWidth()));
    g.setColour(theme.colors.well);
    g.fillRect(position.getBounds().getUnion(elapsed.getBounds()).expanded(4, 3));
    g.setColour(theme.colors.line);
    g.drawHorizontalLine(getHeight() - footer_size, 0, static_cast<float>(getWidth()));

}

void Workspace::resized() {
    auto bounds = getLocalBounds();
    if (opening_panel) opening_panel->setBounds(bounds);
    chain_panel.fit();
    effect_panel.fit();
    if (instrument_panel.isVisible()) size_instrument();
    if (versions_window) versions_window->fit();
    auto top = bounds.removeFromTop(menu_size);
    mixing.setBounds(top.removeFromRight(88).reduced(1));
    production_button.setBounds(top.removeFromRight(110).reduced(1));
    layout_choice.setBounds(top.removeFromRight(getWidth() >= 1100 ? 150 : 0).reduced(4, 3));
    // Eight menus come first. View offers the layouts too, so their list gives way in a narrow window.
    title_area = top.removeFromRight(std::clamp(top.getWidth() - 570, 120, 330));
    place_title();
    menu.setBounds(top);
    production_button.setToggleState(!show_mixer, juce::dontSendNotification);
    mixing.setToggleState(show_mixer, juce::dontSendNotification);
    auto footer = bounds.removeFromBottom(footer_size);
    auto transport_row = bounds.removeFromBottom(transport_size).reduced(9, 6);
    auto place = [](juce::Component& c, juce::Rectangle<int>& row, int width) {
        c.setBounds(row.removeFromLeft(width).reduced(2, 1));
    };
    // The lamp of the instrument mode keeps its place in the narrowest window, beside six transport buttons.
    // The elapsed time gives way first.
    const bool tight = getWidth() < 1000;
    for (auto* button : {&start_button, &end_button, &play_button, &stop_button, &take_button, &click_button}) place(*button, transport_row, tight ? 40 : 44);
    // Narrow windows offer both modes in the Audio menu alone.
    const bool modes = getWidth() >= 1180;
    punch_button.setVisible(modes);
    loop_button.setVisible(modes);
    if (modes) {
        auto lamps = transport_row.removeFromLeft(142).reduced(2, 6);
        punch_button.setBounds(lamps.removeFromLeft(72).reduced(1, 0));
        loop_button.setBounds(lamps.reduced(1, 0));
    }
    transport_row.removeFromLeft(tight ? 4 : 10);
    const int space = getWidth() >= 1050 ? 20 : 0;
    transport_row.removeFromLeft(space);
    place(position, transport_row, 94 + space);
    elapsed.setVisible(!tight);
    if (tight) elapsed.setBounds(position.getBounds());
    else place(elapsed, transport_row, 92 + space);
    place(playback_target, transport_row, tight ? 72 : 84);
    const auto keys_room = transport_row.removeFromLeft(std::max(0, transport_row.getWidth() - (tight ? 342 : 360))).reduced(3, 6);
    keys_button.setBounds(keys_room.withSizeKeepingCentre(std::min(keys_room.getWidth(), KeysLamp::full_width), keys_room.getHeight()));
    transport_row = transport_row.reduced(0, 5);
    place(effective_tempo, transport_row, 90);
    place(meter, transport_row, 55 + space);
    place(snap, transport_row, 116);

    audio_button.setBounds(transport_row.removeFromRight(75).reduced(2, 1));
    device_label.setBounds(footer.removeFromRight(std::min(getWidth() / 2, 380)).reduced(10, 0));
#ifdef _WIN32
    if (live_request.isVisible()) live_request.setBounds(footer.removeFromLeft(170).reduced(6, 2));
    if (script_stop.isVisible()) script_stop.setBounds(footer.removeFromLeft(110).reduced(6, 2));
    if (editor_wait.isVisible()) {
        const auto wanted = juce::GlyphArrangement::getStringWidthInt(editor_wait.getFont(), editor_wait.getText()) + 24;
        editor_wait.setBounds(footer.removeFromLeft(std::min(wanted, std::max(120, footer.getWidth() - 260))).reduced(4, 0));
        editor_wait_apply.setBounds(footer.removeFromLeft(70).reduced(4, 2));
        editor_wait_close.setBounds(footer.removeFromLeft(70).reduced(4, 2));
    }
#endif
    status.setBounds(footer.reduced(10, 0));
    if (export_busy) {
        auto row = bounds.removeFromBottom(export_row_size).reduced(8, 3);
        export_cancel.setBounds(row.removeFromRight(110));
        export_cancel.toFront(false);
        export_progress.setBounds(row.removeFromRight(std::min(getWidth() / 4, 200)).reduced(6, 4));
        export_status.setBounds(row.reduced(4, 0));
    }
    if (comparison) compare_bar.setBounds(bounds.removeFromBottom(CompareBar::height));
    const auto target = state.selection.editing(*state.view.project);
    const bool piano = show_piano && target.source && !show_mixer;
    // The docked mixer steps aside while the Piano Roll is open, in every layout, and returns when it closes.
    const bool docked = dock_mixer && !piano;
    mixer.setVisible(show_mixer || docked);
    for (juce::Component* part : std::initializer_list<juce::Component*>{
            &arrangement, &arrange_title, &arrange_scroll, &patterns_button, &assets_button, &instruments_button,
            &rack_button, &notes_button, &add_button, &tool, &lane_height,
            &arrange_zoom_in, &arrange_zoom_out})
        part->setVisible(!show_mixer);
    library_button.setVisible(!show_mixer && sounds);
    if (tray->isVisible() != (tray_open && !show_mixer)) tray->setVisible(!tray->isVisible());
    if (sounds) sounds->setVisible(show_library && !show_mixer);
    // Tempo and meter changes are edited from the ruler. The lanes stay available from the View menu.
    conductor_button.setVisible(false);
    if (show_mixer) {
        track_name.setVisible(false);
        for (juce::Component* part : std::initializer_list<juce::Component*>{
                &divider, &patterns, &assets, &instruments.list, &rack_window, &roll, &roll_scroll,
                &splitter, &piano_button, &key_tonic, &key_scale, &key_status, &context, &roll_zoom_in, &roll_zoom_out, &record_button})
            part->setVisible(false);
        dock_splitter.setVisible(false);
        piano_open = false;
        mixer.set_docked(false);
        mixer.setBounds(bounds);
        return;
    }
    instruments_button.setToggleState(show_instruments, juce::dontSendNotification);
    rack_button.setToggleState(show_rack, juce::dontSendNotification);
    notes_button.setEnabled(target.source != nullptr);
    notes_button.setToggleState(piano, juce::dontSendNotification);
    piano_button.setToggleState(piano, juce::dontSendNotification);

    auto arrange_bar = bounds.removeFromTop(header_size).reduced(9, 3);
    place(patterns_button, arrange_bar, 75);
    place(assets_button, arrange_bar, 66);
    if (sounds) place(library_button, arrange_bar, 66);
    library_button.setToggleState(show_library, juce::dontSendNotification);
    place(instruments_button, arrange_bar, 100);
    arrange_bar.removeFromLeft(9);
    place(add_button, arrange_bar, 104);
    place(lane_height, arrange_bar, getWidth() < 900 ? 85 : 104);
    place(tool, arrange_bar, 96);
    place(rack_button, arrange_bar, 60);
    place(notes_button, arrange_bar, 64);
    conductor_button.setToggleState(arrangement.conductor, juce::dontSendNotification);
    arrange_zoom_in.setBounds(arrange_bar.removeFromRight(31).reduced(2, 1));
    arrange_zoom_out.setBounds(arrange_bar.removeFromRight(31).reduced(2, 1));
    arrange_title.setBounds(arrange_bar.getWidth() > 84 ? arrange_bar.removeFromRight(80) : juce::Rectangle<int>{});
    patterns_button.setToggleState(show_patterns, juce::dontSendNotification);
    patterns.setVisible(show_patterns);
    rack_window.setVisible(show_rack);
    arrangement.show_pattern_lane = show_rack;
    instruments.list.setVisible(show_instruments);
    dock_splitter.setVisible(docked);
    if (docked) {
        // The docked mixer spans the full window width beneath the browser, arrangement and editors.
        const auto height = std::clamp(dock_height, 220, std::max(220, bounds.getHeight() - 200));
        mixer.set_docked(true);
        mixer.setBounds(bounds.removeFromBottom(height));
        dock_splitter.setBounds(bounds.removeFromBottom(6));
    }
    divider.setVisible(show_patterns || show_assets || show_instruments || (show_library && sounds));
    if (divider.isVisible()) {
        const auto side = bounds.removeFromLeft(std::clamp(browser_width, 248, std::clamp(getWidth() - 760, 248, 420)));
        patterns.setBounds(side);
        assets.setBounds(side);
        if (sounds) sounds->setBounds(side);
        instruments.list.setBounds(side);
        divider.setBounds(bounds.removeFromLeft(5));
    }
    if (tray->isVisible()) tray->setBounds(bounds.removeFromBottom(std::min(VariantTray::height, bounds.getHeight() / 2)));
    if (show_rack && bounds.getWidth() > 0) {
        const auto room = panel_room();
        auto box = rack_window.getBounds();
        if (!rack_positioned && room.getWidth() > 0) {
            box = room.withSizeKeepingCentre(std::min(990, room.getWidth()), std::min(rack_height, room.getHeight()));
            rack_positioned = true;
        }
        rack_window.setBounds(box.constrainedWithin(room));
    }

    assets_button.setToggleState(show_assets, juce::dontSendNotification);
    assets.setVisible(show_assets);

    if (piano && !piano_open) lower_height = std::max(lower_height, bounds.getHeight() * 3 / 5);
    piano_open = piano;
    const bool key_on = key_tonic.getSelectedId() > 1;
    const bool has_key_status = key_on && key_status.getText().isNotEmpty();
    if (piano) {
        const auto minimum = 180;
        const auto reserve = 130;
        auto lower = bounds.removeFromBottom(std::clamp(lower_height, minimum, std::max(minimum, bounds.getHeight() - reserve)));
        splitter.setBounds(bounds.removeFromBottom(6));
        auto lower_bar = lower.removeFromTop(header_size).reduced(9, 3);
        place(piano_button, lower_bar, 108);
        place(key_tonic, lower_bar, 82);
        if (key_on) place(key_scale, lower_bar, 114);
        roll_zoom_in.setBounds(lower_bar.removeFromRight(31).reduced(2, 1));
        roll_zoom_out.setBounds(lower_bar.removeFromRight(31).reduced(2, 1));
        lower_bar.removeFromRight(6);
        record_button.setBounds(lower_bar.removeFromRight(46).reduced(2, 1));
        if (has_key_status) {
            const auto wanted = juce::GlyphArrangement::getStringWidthInt(key_status.getFont(), key_status.getText()) + 12;
            const auto width = std::min(wanted, std::max(0, lower_bar.getWidth() * 2 / 3));
            key_status.setBounds(lower_bar.removeFromLeft(width).reduced(4, 1));
        }
        context.setBounds(lower_bar.reduced(4, 1));
        roll_scroll.setBounds(lower.removeFromBottom(12).withTrimmedLeft(keyboard_width));
        roll.setBounds(lower);
    }
    roll.setVisible(piano);
    roll_scroll.setVisible(piano);
    splitter.setVisible(piano);
    piano_button.setVisible(piano);
    key_tonic.setVisible(piano);
    key_scale.setVisible(piano && key_on);
    key_status.setVisible(piano && has_key_status);
    context.setVisible(piano);
    roll_zoom_in.setVisible(piano);
    roll_zoom_out.setVisible(piano);
    record_button.setVisible(piano);
    arrange_scroll.setBounds(bounds.removeFromBottom(12).withTrimmedLeft(header_width));
    arrangement.setBounds(bounds);
    arrangement.viewport_changed();
    arrange_scroll.sync(arrangement.getWidth() - header_width, layout_end);
    if (show_piano) roll_scroll.sync(roll.getWidth() - keyboard_width, clip_end);
}

void Workspace::change_theme() {
    theme.apply(dark);
    rack_window.setBackgroundColour(theme.colors.panel);
    position.setColour(juce::Label::textColourId, theme.colors.accent);
    elapsed.setColour(juce::Label::textColourId, theme.colors.muted);
    record_button.setColour(juce::TextButton::buttonOnColourId, theme.colors.danger);
    key_status.setColour(juce::Label::textColourId, theme.colors.focus);
    playback_target.setColour(juce::Label::textColourId, theme.colors.accent);
    inspector.apply_theme(theme.colors);
    patterns.apply_theme();
    assets.apply_theme();
    if (sounds) sounds->apply_theme();
    status.setColour(juce::Label::textColourId, warning ? theme.colors.danger : theme.colors.ink);
    sendLookAndFeelChange();
    if (send_window) {
        send_window->setBackgroundColour(theme.colors.panel);
        send_window->sendLookAndFeelChange();
    }
    if (relations_window) {
        relations_window->setBackgroundColour(theme.colors.panel);
        relations_window->sendLookAndFeelChange();
    }
    if (phase_window) {
        phase_window->setBackgroundColour(theme.colors.panel);
        phase_window->sendLookAndFeelChange();
    }
    if (render_panel) render_panel->apply_theme();
    if (audio_render_panel) audio_render_panel->apply_theme();
    if (settings_panel) {
        settings_window->setBackgroundColour(theme.colors.panel);
        settings_window->sendLookAndFeelChange();
        settings_panel->apply_theme();
    }
    repaint();
}

void Workspace::refresh() {
    if (arrangement.item_panel) arrangement.item_panel->load();
    if (relations_panel) relations_panel->refresh();
    if (show_instruments) instruments.list.updateContent();
    if (!show_mixer) {
        const bool editable = state.selection.editing(*state.view.project).source != nullptr;
        if (notes_button.isEnabled() != editable || roll.isVisible() != (show_piano && editable)) resized();
    }
    if (editor_session.phase && !applying_device) {
        const auto track = std::ranges::find(state.view.project->tracks, edited_track, &Track::id);
        if (editor_generation != state.generation || track == state.view.project->tracks.end() ||
            track->instrument.type != editor_base.type || track->instrument.schema != editor_base.schema ||
            (track->instrument != editor_base && editor_session.phase() == EditorPhase::opening)) {
            close_device_editor();
        } else if (track->instrument != editor_base) {
            try {
                editor_session.restore(state.devices.effective(track->instrument));
                editor_base = track->instrument;
            } catch (const std::exception& e) {
                close_device_editor();
                report(error_text(e));
            }
        }
    }
    if (current_generation != state.generation) stop_comparing(); // It belongs to the project before.
    refresh_compare();
    if (tray->isVisible()) {
        if (current_generation != state.generation) tray->close();
        else if (const auto place = arrangement.versions_here(); place && place != tray->place()) tray->show(*place);
        else tray->refresh();
    }
    if (current_generation != state.generation) {
        transport.midi.outputs.reopen();
        arrangement.reset_track_heights();
        state.version_base.clear();
        refresh_versions();
        track_name.setVisible(false);
        current_generation = state.generation;
        juce::MessageManager::callAsync([guard = juce::Component::SafePointer<Workspace>(this)] {
            // Opening a project loads them itself. This covers new documents, recovery and restored versions.
            if (guard && guard->plugins_generation != guard->state.generation) guard->load_project_plugins(true);
        });
        close_instrument();
        layout_revision = ~Revision{};
        effective_tempo.hideEditor(true);
        tempo_edit_base.reset();
        arrangement.reset();
        if (show_rack || show_patterns) {
            rack.cancel();
            show_rack = show_patterns = false;
            resized();
        }
        transport.replace_workspace();
        audition_track.reset();
    }
    arrangement.viewport_changed();
    arrange_scroll.sync(arrangement.getWidth() - header_width, layout_end);
    if (show_piano) roll_scroll.sync(roll.getWidth() - keyboard_width, clip_end);
    roll.changed_clip();
    if (keys_track != state.selection.track) {
        keys_track = state.selection.track;
        roll.release_all_keys(false);
    }
    show_keys();
    roll.repaint();
    if (properties_popup && properties_popup->isVisible()) inspector.refresh();
    if (instrument_panel.isVisible()) {
        const auto& tracks = state.view.project->tracks;
        if (std::ranges::find(tracks, instrument_editor.shown(), &Track::id) == tracks.end()) close_instrument();
        else instrument_editor.refresh();
    }
    const auto v = state.selection.editing(*state.view.project);
    if (audition_track) {
        const auto& tracks = state.view.project->tracks;
        const auto found = std::ranges::find(tracks, *audition_track, &Track::id);
        const auto selected = v.track ? v.track->id : TrackId{};
        if ((audition_track->value != 0 && (found == tracks.end() || found->instrument != audition_instrument)) ||
            (!instrument_editor.isShowing() && selected != *audition_track)) {
            transport.cancel_audition();
            audition_track.reset();
        }
    }
    clip_end = v.source ? v.source->length.value : bar;
    if (layout_revision != state.view.revision) {
        const auto timing_end = std::max(state.view.project->tempos.back().start, state.view.project->meters.back().start);
        auto content_end = std::max(timing_end, playback_extent(*state.view.project));
        for (const auto& marker : state.view.project->markers)
            content_end = std::max(content_end, Tick{marker.start.value + marker.length.value});
        layout_end = std::max(state.meter().tick(9, 1, 0).value, state.meter().next_bar(content_end).value);
        layout_revision = state.view.revision;
    }
    arrange_scroll.sync(arrangement.getWidth() - header_width, layout_end);
    if (show_piano) roll_scroll.sync(roll.getWidth() - keyboard_width, clip_end);
    juce::String clip_label = "No clip or pattern selected";
    if (v.source) {
        const auto count = state.uses(v.source->id);
        clip_label = "Source  " + juce::String(v.source->name);
        if (state.selection.pattern_placement.value)
            clip_label += "    /    Placement " + juce::String(static_cast<juce::int64>(state.selection.pattern_placement.value));
        if (v.track) clip_label += "    /    " + juce::String(v.track->name);
        if (count > 1) clip_label += "  /  Shared by " + juce::String(count) + " placements";
        else if (!v.clip) clip_label += count == 0 ? "  /  Unplaced pattern" : "  /  Pattern editor";
        if (v.clip && v.clip->name != v.source->name) clip_label += "  /  " + juce::String(v.clip->name);
        if (!v.track) clip_label += "  /  Audition: " + juce::String(kj::device_label(state.devices, {}));
        if (v.source->notes.empty()) clip_label += "  /  Click the grid to add a note";
    }
    context.setText(clip_label, juce::dontSendNotification);
    sync_piano_key_check();
    if (show_patterns) patterns.refresh();
    if (show_rack) rack.refresh();
    if (show_assets) assets.refresh();
    if (show_mixer || dock_mixer) mixer.refresh();
    refresh_fx();
    if (!delivered_edit || !transport.acknowledge_edit(checkpoint_source, edited_track, *delivered_edit, state.view.project, state.view.revision)) {
        if (applying_device) transport.cancel_parameter_preview();
        transport.revision(state.view.revision);
        transport.update(sounding());
    }
    update_title();
}

void Workspace::sync_piano_key_check() {
    const int tonic_id = key_tonic.getSelectedId();
    const bool enabled = tonic_id > 1;
    const auto v = state.selection.editing(*state.view.project);
    if (!enabled) {
        roll.key_check = {};
        key_mapping.update(state, v, false, {});
        const bool had_status = key_status.getText().isNotEmpty();
        key_status.setText({}, juce::dontSendNotification);
        key_status.setTooltip({});
        if (had_status) resized();
        roll.repaint();
        return;
    }
    const int tonic = std::clamp(tonic_id - 2, 0, 11);
    const auto scale_idx = static_cast<std::size_t>(std::clamp(key_scale.getSelectedId(), 1, static_cast<int>(key_scales.size())) - 1);
    roll.key_check.key = make_key_signature(tonic, key_scales[scale_idx].id);
    key_mapping.update(state, v, true, [guard = juce::Component::SafePointer<Workspace>(this)] {
        if (guard) guard->sync_piano_key_check();
    });
    roll.key_check.mapping = key_mapping.mapping();
    roll.key_check.pending = key_mapping.busy();
    const auto next_status = roll.key_check.status_text();
    const bool status_changed = next_status != key_status.getText();
    key_status.setText(next_status, juce::dontSendNotification);
    key_status.setTooltip(next_status);
    if (status_changed) resized();
    roll.repaint();
}

void Workspace::place_title() {
    auto area = title_area;
    const auto wanted = juce::GlyphArrangement::getStringWidthInt(project_title.getFont(), project_title.getText().upToLastOccurrenceOf("  *", false, false) + "  *") + 12;
    // The unsaved mark keeps its place, so that the switch does not move with an edit. The name gives way down to 60 pixels.
    const auto width = song_switch.fitting(area.getWidth() - std::min(wanted, std::max(60, area.getWidth() / 2)) - 4);
    project_title.setBounds(area.removeFromLeft(std::min(wanted, area.getWidth() - width - 4)));
    song_switch.setBounds(area.withTrimmedLeft(4).withWidth(width).withSizeKeepingCentre(width, 19));
}

void Workspace::update_title() {
    const auto name = juce::String(state.display_name());
    if (const auto shown = name + (state.dirty() ? "  *" : ""); shown != project_title.getText()) {
        project_title.setText(shown, juce::dontSendNotification);
        place_title();
    }
    if (title_changed) title_changed(name + (state.dirty() ? " *" : "") + " | KJ");
    // Every way to open or save a project ends here, the ones of agents included.
    if (titled != state.path || project_title.getTooltip().isEmpty()) {
        titled = state.path;
        project_title.setTooltip(titled.empty() ? juce::String("Not saved yet") : juce_path(titled).getFullPathName());
        if (!titled.empty()) recent.add(juce_path(titled));
        refresh_versions(); // The first save starts the history.
    }
    auto text = message.isNotEmpty() ? message
        : name +
            (state.dirty() ? "  /  Unsaved changes" : state.read_only() ? "  /  Read-only file" : "  /  Project");
#ifdef _WIN32
    if (live_status.isNotEmpty()) text = live_status + "  /  " + text;
#endif
    const auto unavailable = std::ranges::count_if(state.view.project->tracks, [this](const Track& track) {
        return !audio_only(track.instrument) && !state.devices.resolve(track.instrument);
    });
    if (unavailable != 0)
        text = juce::String(static_cast<int>(unavailable)) + " unavailable instrument track(s)  /  " + text;
    const auto unavailable_assets = std::ranges::count_if(state.view.project->assets,
        [](const AudioAsset& asset) { return !asset.content; });
    if (unavailable_assets != 0)
        text = juce::String(static_cast<int>(unavailable_assets)) + " unavailable audio asset(s)  /  Open Assets  /  " + text;
    status.setText(text, juce::dontSendNotification);
    status.setColour(juce::Label::textColourId, warning ? theme.colors.danger : theme.colors.ink);
}

void Workspace::report(juce::String value, bool error) {
    message = std::move(value);
    warning = error;
    update_title();
}

void Workspace::timerCallback() {
    if (close_after_export) {
        if (!transport.drained() || active_export || active_render || active_compare) return;
#ifdef _WIN32
        if (!live.drained() || transport.domain().outstanding()) return;
#endif
        stopTimer();
        auto finish = std::move(close_after_export);
        finish();
        return;
    }
    if (!applying_fx) service_editor(fx_session, true);
    if (fx_session.monitor) {
        // The open effect editor receives the same input its slot processes during playback.
        auto& tap = transport.effect_tap();
        std::array<float, 4096> l{}, r{};
        for (int pass = 0; pass < 4; ++pass) {
            const auto count = tap.read(l, r);
            if (!count) break;
            try { fx_session.monitor(std::span(l).first(count), std::span(r).first(count), transport.output_rate()); }
            catch (const std::exception& e) { report(error_text(e)); fx_session.monitor = {}; break; }
        }
    }
    if (!applying_device) service_editor(editor_session, false);
    if (!instrument_editor.isShowing()) instrument_editor.abandon_drag();
    update_export_progress();
    refresh_render();
    refresh_audio_render();
    if (settings_panel) settings_panel->sync();
    if (mixer.isVisible()) mixer.tick(transport);
    show_fx_readings();
    state.preset_work.poll();
    tick_autosave();
    state.tick_moment(std::chrono::steady_clock::now(), !transport.recording() && !pending_midi && !state.opening &&
                      !juce::ModifierKeys::getCurrentModifiersRealtime().isAnyMouseButtonDown());
    if (const auto problem = state.take_moment_error()) {
        try { std::rethrow_exception(problem); }
        catch (const std::exception& e) { report("Could not keep a moment in the history  /  " + error_text(e)); }
    }
#ifdef _WIN32
    live.tick();
    update_notifications();
    if (isShowing() && !state.opening) {
        if (const auto request = live.pending_file(); request && request->id != prompted_file_id) {
            review_file();
        }
    }
    const auto connection_status = live.status();
    if (connection_status != live_status) {
        live_status = connection_status;
        update_title();
    }
    show_live_request();
    show_editor_wait();
    show_script();
#endif
    roll.release_lifted_keys(); // Also when a menu took the key up.
    transport.service_midi(state.view.project, state.selection.track);
    if (transport.midi.outputs.conflict.exchange(false))
        report("Different MIDI patches share one output channel. Choose separate channels.", false);
    if (transport.midi.outputs.overload.exchange(false))
        report("MIDI output overloaded. Affected notes released.", false);
    if (transport.midi.outputs.clock_position_out_of_range.exchange(false))
        report("MIDI song position exceeds the device limit. Sending clock pulses only.", false);
    if (transport.midi.outputs.full.exchange(false))
        report("Too many MIDI routes on one port. Use another output.", false);
    if (transport.midi.inputs.missing.exchange(false)) report("Choose a playable instrument for this track.", false);
    if (transport.midi.inputs.overload.exchange(false)) report("MIDI overload. Live notes released.", false);
    if (heard_original && (heard_original->base != state.view.project || !juce::KeyPress::isKeyCurrentlyDown(heard_original->key))) stop_original();
    tick_recording();
    transport.update(sounding());
    transport.collect();
    if (chain_panel.isVisible()) fx_chain.refresh_timing();
    if (properties_popup && !properties_popup->isVisible()) properties_popup.reset(); // Escape or a click outside closed it.
    arrange_scroll.sync(arrangement.getWidth() - header_width, layout_end);
    if (show_piano) roll_scroll.sync(roll.getWidth() - keyboard_width, clip_end);
    const auto now = transport.position();
    const auto preview = transport.pattern_context();
    const auto in_arrangement = preview.value == 0;
    playback_target.setText(transport.counting() ? "COUNT" : transport.midi_pass() ? "MIDI REC" :
                            transport.recording_pass() ? "TAKE " + juce::String(static_cast<juce::int64>(transport.recording_pass())) :
                            transport.recording() ? "REC" : in_arrangement ? "SONG" : "PATTERN", juce::dontSendNotification);
    if (arrangement.show_arrangement_playhead != in_arrangement || (in_arrangement && arrangement.playhead != now)) {
        arrangement.show_arrangement_playhead = in_arrangement;
        if (in_arrangement) arrangement.playhead = now;
        arrangement.repaint();
    }
    roll.arrangement_context = in_arrangement;
    const auto relative = !in_arrangement && state.selection.pattern == preview ? std::optional<Tick>(now) : std::nullopt;
    if (roll.pattern_playhead != relative) { roll.pattern_playhead = relative; if (show_piano) roll.repaint(); }
    if (roll.playhead != now) { roll.playhead = now; if (show_piano) roll.repaint(); }
    if (show_rack) {
        rack.show_playhead(preview, now);
        const auto selected = state.selection.pattern;
        const auto looping = !in_arrangement && selected == preview && transport.loop_tempo();
        rack.show_tempo(looping ? *transport.loop_tempo() :
                        pattern_loop_tempo(*state.view.project, selected, transport.arrangement_position()), looping);
    }
    const auto [bpm, location, milliseconds] = transport.clock(state.elapsed(), state.meter());
    position.setText((in_arrangement ? "" : "Loop ") + musical_position(location), juce::dontSendNotification);
    if (!effective_tempo.isBeingEdited())
        effective_tempo.setText(bpm_text(bpm), juce::dontSendNotification);
    meter.setText(juce::String(location.meter.numerator) + "/" + juce::String(location.meter.denominator), juce::dontSendNotification);
    elapsed.setText(juce::String(milliseconds / 60'000) + ":" +
                    juce::String((milliseconds / 1000) % 60).paddedLeft('0', 2) + "." +
                    juce::String(milliseconds % 1000).paddedLeft('0', 3), juce::dontSendNotification);
    play_button.setColour(juce::TextButton::buttonColourId, transport.pending_play() ?
        theme.colors.focus.interpolatedWith(theme.colors.panel, 0.6f) : theme.colors.grid);
    play_button.setButtonText(transport.pending_play() ? "Cancel" : transport.running() ? "Pause" : "Play");
    play_button.setTitle(play_button.getButtonText());
    play_button.setTooltip(play_button.getButtonText() + "  (Space)");
    stop_button.setTooltip("Stop");
    play_button.setToggleState(transport.running(), juce::dontSendNotification);
    auto device_text = transport.error().isNotEmpty() ? transport.error() : transport.device_text();
    const auto records = transport.hosting(*state.view.project);
    if (instrument_editor.isShowing()) {
        instrument_editor.refresh_midi();
        instrument_editor.refresh_host(records);
    }
    const auto fault = std::ranges::find_if(records, [](const auto& entry) { return *entry.reason != 0; });
    if (fault != records.end()) {
        const auto* provider = fault->slot.value ? state.devices.processor_effect(fault->type) : state.devices.find(fault->type);
        device_text = juce::String(fault->slot.value ? "FX  /  " : "Instrument  /  ") +
            (provider ? juce::String(std::string(provider->name)) : "Device") +
            "  /  " + (std::string_view(fault->state) == "restarting" ? "Restarting" : fault->reason);
    }
    device_label.setColour(juce::Label::textColourId, fault == records.end() ? theme.colors.ink : theme.colors.danger);
    device_label.setText(device_text, juce::dontSendNotification);
    device_label.setTooltip(device_text);
}

void Workspace::tempo_entered() {
    const auto base = std::exchange(tempo_edit_base, std::nullopt);
    const auto looped = std::exchange(tempo_edit_loop, {});
    const auto result = Inspector::parse(effective_tempo.getText().replaceCharacter(',', '.'));
    if (!result || *result < min_tempo / 1000.0 || *result > max_tempo / 1000.0) {
        report("Tempo must be between 10 and 999 BPM.");
    } else {
        const auto milli = static_cast<unsigned>(std::lround(*result * 1000));
        if (looped.value) {
            if (looped == transport.pattern_context() && milli != tempo_point.milli_bpm) rack.loop_pattern(looped, milli);
        } else if (base && milli != tempo_point.milli_bpm) {
            const std::array commands{Command{EditTempoPoint{tempo_point.id, milli}}};
            try { state.commit(commands, *base); } catch (const std::exception& e) { report(error_text(e)); }
        }
    }
    const auto bpm = transport.clock(state.elapsed(), state.meter()).milli_bpm;
    effective_tempo.setText(bpm_text(bpm), juce::dontSendNotification);
}

juce::StringArray Workspace::getMenuBarNames() {
#ifdef _WIN32
    return {"File", "Edit", "View", "Track", "Audio", "Options", "Session", "Help"};
#else
    return {"File", "Edit", "View", "Track", "Audio", "Options", "Help"};
#endif
}

juce::PopupMenu Workspace::getMenuForIndex(int index, const juce::String&) {
    juce::PopupMenu m;
    if (index == 0) {
        m.addItem(new_project, "New Project    Ctrl+N");
        m.addItem(open_project, "Open Project...    Ctrl+O");
        juce::PopupMenu projects;
        for (int i = 0; i < recent.projects().size(); ++i) {
            const juce::File file(recent.projects()[i]);
            projects.addItem(recent_project + i, file.getFileNameWithoutExtension() + "    " + file.getParentDirectory().getFullPathName());
        }
        projects.addSeparator();
        projects.addItem(clear_recent, "Clear List");
        m.addSubMenu("Open Recent", projects, !recent.projects().isEmpty());
        m.addItem(recover_unsaved, "Recover Unsaved Work...", autosaver != nullptr);
        m.addItem(recover_project, "Recover Project...");
        m.addSeparator();
        m.addItem(save, "Save    Ctrl+S");
        m.addItem(save_as, "Save As...    Ctrl+Shift+S");
        m.addItem(save_checkpoint, "Save Checkpoint    Ctrl+Alt+S", static_cast<bool>(state.writer()));
        m.addItem(versions_view, "Versions...    Ctrl+Alt+V");
        m.addSeparator();
        m.addItem(import_tracks, "Import Audio as Tracks...", !asset_busy);
        m.addItem(import_audio, "Import Audio Assets...", !asset_busy);
        m.addItem(render_window, "Render...    Ctrl+Alt+R");
        m.addItem(export_reference_wave, "Export Reference Mono WAV...", !export_busy);
    } else if (index == 1) {
        const auto named = [this](const char* verb, bool forward) {
            const auto step = state.step_name(forward);
            return juce::String(verb) + (step.empty() ? "" : " " + juce::String::fromUTF8(step.c_str()));
        };
        m.addItem(undo, named("Undo", false) + "    Ctrl+Z", state.history_available(false));
        m.addItem(redo, named("Redo", true) + "    Ctrl+Shift+Z / Ctrl+Y", state.history_available(true));
        m.addSeparator();
        m.addItem(select_all, "Select All    Ctrl+A");
        const auto arranging = !state.selection.piano;
        const auto has_items = !state.selection.clips.empty() || !state.selection.regions.empty() ||
                               arrangement.time_selection.has_value();
        m.addItem(cut_items, "Cut    Ctrl+X", arranging && has_items);
        m.addItem(copy_notes, arranging ? "Copy    Ctrl+C" : "Copy Notes    Ctrl+C",
                  arranging ? has_items : !state.selection.notes.empty());
        m.addItem(paste_notes, arranging ? "Paste at Playhead    Ctrl+V" : "Paste Notes    Ctrl+V",
                  arranging ? !items.empty() : !clipboard.empty());
        m.addItem(duplicate, "Duplicate    Ctrl+D");
        m.addItem(duplicate_linked, "Duplicate Linked    Ctrl+Shift+D",
                  !state.selection.clips.empty() || state.selection.pattern_placement.value != 0);
        m.addItem(make_unique, "Make Unique", state.selection.clip.value != 0 || state.selection.pattern_placement.value != 0);
        m.addItem(split_items, "Split at Playhead    S");
        m.addItem(item_properties, "Item Properties...    F2", arranging && state.selection.regions.size() == 1);
        const bool timed = arranging && arrangement.time_selection.has_value();
        m.addItem(split_time_selection, "Split at Time Selection    Shift+S", timed);
        m.addItem(trim_time_selection, "Trim Items to Time Selection", timed);
        m.addItem(delete_time_selection, "Delete Contents of Time Selection    Ctrl+Delete", timed);
        m.addItem(group_items, "Group Items    Ctrl+G", arranging && state.selection.regions.size() > 1);
        m.addItem(ungroup_items, "Remove Items from Group    Ctrl+Shift+G", arranging && !state.selection.regions.empty());
        m.addItem(glue_items, "Glue Items    Alt+G", arranging && !state.selection.regions.empty());
        m.addItem(normalize_items, "Normalize Items", arranging && !state.selection.regions.empty());
        m.addItem(try_part_variant, show_mixer ? "New Sound of the Channel    V" : "New Variant    V", arranging);
        m.addItem(next_take, show_mixer ? "Next Sound    T" : "Next Variant or Take    T", arranging);
        m.addItem(previous_take, show_mixer ? "Previous Sound    Shift+T" : "Previous Variant or Take    Shift+T", arranging);
        m.addItem(implode_takes, "Implode Items into Takes", arranging && state.selection.regions.size() > 1);
        m.addItem(toggle_snap, "Snap to Grid    Alt+S", true, snap.getSelectedId() != 5);
        m.addItem(quantize_notes, roll.typing_keyboard ? "Quantize Note Starts    Ctrl+Q" : "Quantize Note Starts    Q / Ctrl+Q",
                  state.selection.piano && !state.selection.notes.empty() && roll.snap > 0);
        m.addItem(typing_keys, "Instrument Mode    Ctrl+K", true, roll.typing_keyboard);
        m.addItem(preview_automation, "Previews Follow Automation", true, transport.auditions_follow_automation());
        m.addItem(record_keys, "Step Input    Ctrl+E", show_piano && roll.isVisible() && !transport.midi_pass(), roll.recording);
        m.addItem(delete_selection, "Delete    Delete / Backspace");
    } else if (index == 2) {
        m.addItem(piano_view, "Piano Roll", true, show_piano);
        m.addItem(pattern_library, "Patterns    Ctrl+B", true, show_patterns);
        m.addItem(channel_rack, "Channel Rack    Ctrl+R", true, show_rack);
        m.addItem(assets_view, "Audio Assets", true, show_assets);
        if (sounds) m.addItem(library_view, "Sample Library", true, show_library);
        m.addItem(conductor_view, "Tempo and Time Signature Lanes", true, arrangement.conductor);
        m.addItem(automation_view, "Automation    A", true, arrangement.automation);
        m.addItem(automation_lanes_view, "Automation Lanes    Alt+A", true, arrangement.automation_lanes);
        m.addItem(mixer_dock, "Mixer (docked)    Ctrl+M", true, dock_mixer && !show_mixer);
        m.addItem(mixer_view, "Mixer (full view)", true, show_mixer);
        juce::PopupMenu layouts;
        layouts.addItem(layout_producer, "Producer", true, layout_choice.getSelectedId() == 1);
        layouts.addItem(layout_engineer, "Sound Engineer", true, layout_choice.getSelectedId() == 2);
        m.addSubMenu("Workspace Layout", layouts);
        m.addItem(tempo_at_playhead, "Tempo at Playhead...    Alt+T");
        m.addItem(meter_at_playhead, "Time Signature at Playhead...    Alt+M");
        m.addItem(section_at_playhead, "Add Section...    Alt+K");
        m.addItem(inspector_view, "Inspector...    I");
        m.addSeparator();
        m.addItem(dark_theme, "Dark Theme", true, dark);
        m.addItem(zoom_in, "Zoom In    + / =");
        m.addItem(zoom_out, "Zoom Out    -");
        m.addSeparator();
        const auto track = state.selection.track;
        m.addItem(track_taller, "Taller Track    Alt+Up", track.value != 0);
        m.addItem(track_shorter, "Shorter Track    Alt+Down", track.value != 0);
        m.addItem(cycle_folder, "Expand, Compact or Collapse Folder    Alt+C", track.value != 0 && arrangement.has_children(track));
        m.addItem(reset_track_layout, "Reset Track Heights and Folders");
    } else if (index == 3) {
        m.addItem(add_track, "Add Track...    Ctrl+T");
        m.addItem(add_child, "Add Subtrack...    Ctrl+Shift+T", state.selection.track.value != 0);
        m.addItem(instrument_view, "Track Instrument...", state.selection.track.value != 0);
        m.addItem(relations_view, "Roles and Relations...    Ctrl+Alt+K");
        m.addItem(phase_view, "Phase...");
        m.addItem(render_to_audio, "Render to Audio...");
    } else if (index == 4) {
        m.addItem(play, transport.running() ? "Pause    Space" : "Play    Space");
        m.addItem(stop, "Stop");
        m.addSeparator();
        m.addItem(record_audio, transport.recording() ? "Stop Recording    R" : "Record Armed Tracks    R");
        m.addItem(record_midi, transport.midi_pass() ? "Stop MIDI Recording" : "Record MIDI on Selected Track",
                  !pending_midi && (!transport.recording() || transport.midi_pass()));
        m.addItem(replace_midi, "Replace MIDI in Recorded Range", !transport.recording() && !pending_midi, replace_input);
        if (pending_midi) m.addItem(recover_midi, "Recover MIDI as New Clip on Selected Track");
        m.addItem(punch_recording, "Punch In and Out at Time Selection", !transport.recording(), transport.recording_mode == RecordingMode::punch);
        m.addItem(loop_recording, "Loop Time Selection into Takes", !transport.recording(), transport.recording_mode == RecordingMode::loop);
        m.addItem(count_recording, "Count One Bar Before Recording", !transport.recording(), transport.count_in);
        m.addItem(metronome_click, "Metronome", true, transport.metronome.load());
    } else if (index == 5) {
        m.addItem(settings_view, "Settings...    Ctrl+,");
        m.addSeparator();
        m.addItem(devices, "Audio Settings...");
        if (plugin_host.rescan) {
            juce::PopupMenu plugins;
            plugins.addItem(plugin_folders, "Plug-in Folders...");
            plugins.addItem(rescan_plugins, "Rescan Plug-ins");
            plugins.addItem(plugin_report, "Scan Report");
            m.addSubMenu("Plug-ins", plugins);
        }
        if (sample_host.folders.list) m.addItem(sample_folders, "Sample Folders...");
    }
#ifdef _WIN32
    else if (index == 6) {
        m.addItem(live_enable, "Enable Local Access", !live.enabled());
        m.addItem(live_review, "Review Connection Request...", live.pending().has_value());
        m.addItem(live_review_import, "Review Audio Import Request...", live.pending_import().has_value());
        m.addItem(live_review_file, "Review Save or Export Request...", live.pending_file().has_value());
        m.addItem(live_revoke, "Revoke All Access", live.enabled());
        m.addItem(live_disable, "Disable Local Access", live.enabled());
        m.addItem(system_notifications, "System Notifications", true, notifications.is_enabled());
        m.addItem(-1, juce::String(notifications.summary()), false);
        const auto connections = live.connections();
        if (!connections.empty()) {
            m.addSeparator();
            m.addSectionHeader("Authorized Clients");
            for (const auto& [client, permissions] : connections) m.addItem(client + " (" + permissions + ")", false, false, [] {});
        }
    }
#endif
    else m.addItem(about, "About KJ");
    return m;
}

bool Workspace::keyPressed(const juce::KeyPress& key) {
    if (state.opening) return true;
    if (dynamic_cast<juce::TextEditor*>(getCurrentlyFocusedComponent())) return false;
    if (roll.typing_key(key)) return true;
    const auto code = key.getKeyCode();
    const bool shift = key.getModifiers().isShiftDown();
    const bool ctrl = key.getModifiers().isCommandDown() || key.getModifiers().isCtrlDown();
    if (code == juce::KeyPress::escapeKey) {
        if (rack.cancel() || arrangement.cancel() || roll.cancel()) return true;
        if (!state.selection.piano && arrangement.clear_time_selection()) return true;
        if (rack_window.isVisible()) { dispatch(channel_rack); return true; }
        return false;
    }
    if (!ctrl && key.getModifiers().isAltDown()) {
        if (code == 't' || code == 'T') { dispatch(tempo_at_playhead); return true; }
        if (code == 'm' || code == 'M') { dispatch(meter_at_playhead); return true; }
        if (code == 'k' || code == 'K') { dispatch(section_at_playhead); return true; }
        if (code == 's' || code == 'S') { dispatch(toggle_snap); return true; }
        if (code == 'c' || code == 'C') { dispatch(cycle_folder); return true; }
        if (!state.selection.piano && (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey)) {
            dispatch(code == juce::KeyPress::upKey ? track_taller : track_shorter);
            return true;
        }
    }
    if (!ctrl && !key.getModifiers().isAltDown() && (code == 'i' || code == 'I')) {
        dispatch(inspector_view);
        return true;
    }
    if (!ctrl && !key.getModifiers().isAltDown() && (code == 'a' || code == 'A') && !state.selection.piano) {
        dispatch(automation_view);
        return true;
    }
    if (!ctrl && key.getModifiers().isAltDown() && (code == 'a' || code == 'A') && !state.selection.piano) {
        dispatch(automation_lanes_view);
        return true;
    }
    if (ctrl && (code == 'T' || code == 't')) {
        if (shift && !state.selection.track.value) return false;
        show_mixer = false;
        resized();
        name_track(shift ? state.selection.track : TrackId{}, ruler_height);
        return true;
    }
    if (!ctrl && key.getModifiers().isAltDown() && (code == 'g' || code == 'G') && !state.selection.piano) {
        dispatch(glue_items);
        return true;
    }
    if (ctrl && key.getModifiers().isAltDown()) {
        if (code == 's' || code == 'S') { dispatch(save_checkpoint); return true; }
        if (code == 'v' || code == 'V') { dispatch(versions_view); return true; }
        if (code == 'k' || code == 'K') { dispatch(relations_view); return true; }
        if (code == 'r' || code == 'R') { dispatch(render_window); return true; }
    }
    if (ctrl) {
        switch (juce::CharacterFunctions::toLowerCase(static_cast<juce::juce_wchar>(code))) {
            case ',': dispatch(settings_view); return true;
            case 'n': dispatch(new_project); return true;
            case 'o': dispatch(open_project); return true;
            case 's': dispatch(shift ? save_as : save); return true;
            case 'z': dispatch(shift ? redo : undo); return true;
            case 'y': dispatch(redo); return true;
            case 'a': dispatch(select_all); return true;
            case 'c': dispatch(copy_notes); return true;
            case 'v': dispatch(paste_notes); return true;
            case 'x': dispatch(cut_items); return true;
            case 'd': dispatch(shift ? duplicate_linked : duplicate); return true;
            case 'b': dispatch(pattern_library); return true;
            case 'r': dispatch(channel_rack); return true;
            case 'm': dispatch(show_mixer ? mixer_view : mixer_dock); return true;
            case 'g': dispatch(shift ? ungroup_items : group_items); return true;
            case 'k': dispatch(typing_keys); return true;
            case 'e': if (!roll.isVisible()) return false; dispatch(record_keys); return true;
            case 'q':
                if (!state.selection.piano || state.selection.notes.empty()) return false;
                dispatch(quantize_notes);
                return true;
            default: break;
        }
    }
    if (!ctrl && !key.getModifiers().isAltDown() && (code == 'q' || code == 'Q') &&
        state.selection.piano && !state.selection.notes.empty()) {
        dispatch(quantize_notes);
        return true;
    }
    if (comparison && !key.getModifiers().isAnyModifierKeyDown() && (code == 't' || code == 'T')) {
        if (comparison->task->mixes[1 - comparison->heard].audio) hear_mix(1 - comparison->heard);
        return true;
    }
    if (!ctrl && !key.getModifiers().isAltDown() && (code == 't' || code == 'T') && !state.selection.piano) {
        dispatch(key.getModifiers().isShiftDown() ? previous_take : next_take);
        return true;
    }
    if (!key.getModifiers().isAnyModifierKeyDown() && !state.selection.piano) {
        if (code == 'v' || code == 'V') { dispatch(try_part_variant); return true; }
        if (code == 'o' || code == 'O') { hear_original(code); return true; }
    }
    if (!key.getModifiers().isAnyModifierKeyDown() && (code == 'r' || code == 'R') && !state.selection.piano) {
        dispatch(record_audio);
        return true;
    }
    if (!ctrl && !key.getModifiers().isAltDown() && (code == 's' || code == 'S')) {
        dispatch(shift ? split_time_selection : split_items);
        return true;
    }
    if (ctrl && !shift && code == juce::KeyPress::deleteKey && arrangement.time_selection && !state.selection.piano) {
        dispatch(delete_time_selection);
        return true;
    }
    if (code == juce::KeyPress::F2Key && !key.getModifiers().isAnyModifierKeyDown()) { dispatch(item_properties); return true; }
    if (code == juce::KeyPress::spaceKey) { dispatch(play); return true; }
    if (code == juce::KeyPress::homeKey && !key.getModifiers().isAnyModifierKeyDown()) { dispatch(go_start); return true; }
    if (code == juce::KeyPress::endKey && !key.getModifiers().isAnyModifierKeyDown()) { dispatch(go_end); return true; }
    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) { dispatch(delete_selection); return true; }
    if (code == '+' || code == '=') { dispatch(zoom_in); return true; }
    if (code == '-') { dispatch(zoom_out); return true; }
    return nudge(key);
}

bool Workspace::keyStateChanged(bool) {
    roll.release_lifted_keys();
    if (heard_original && !juce::KeyPress::isKeyCurrentlyDown(heard_original->key)) stop_original();
    return false;
}

void Workspace::hear_original(int key) {
    if (heard_original || state.opening) return; // The key repeats while it is held.
    if (comparison) return report("Close the comparison to hear Original");
    if (transport.recording() || pending_midi) return report("Stop recording before listening to Original");
    try {
        const auto channel = mixer.chosen_channel(); // The full mixer hides the arrangement, so the keys are about its channels.
        const auto place = show_mixer ? std::nullopt : arrangement.version_place();
        const auto choice = show_mixer ? sound_choice(*state.view.project, channel) : place ? choice_at(*state.view.project, *place) : VariantChoice{};
        if (!choice.several()) return report("There is only one version here. V tries a variant.");
        if (choice.active && !choice.active->value) return report("Original is playing", false);
        const Command command = show_mixer ? Command{SelectSound{{channel}, {}}} : Command{SelectVariant{place->tracks, place->start, place->length, {}}};
        heard_original = HeardOriginal{state.view.project, state.preview(std::span(&command, 1), state.view.revision, max_batch).state.project, key};
        if (show_mixer) mixer.hearing_original.emplace(channel);
        else arrangement.hearing_original = Arrangement::Listening{*place};
        transport.update(sounding());
        show_heard();
        report("Hearing Original  /  Release O to go back", false);
    } catch (const std::exception& e) { report(error_text(e)); }
}

void Workspace::show_versions_of(const VariantPlace& place) {
    tray->show(place);
    tray_open = true;
    resized();
}

void Workspace::show_heard() {
    arrangement.repaint();
    if (tray->isVisible()) tray->refresh();
    if (mixer.isVisible()) mixer.refresh();
}

void Workspace::stop_original() {
    if (!heard_original) return;
    heard_original.reset();
    arrangement.hearing_original.reset();
    mixer.hearing_original.reset();
    transport.update(state.view.project);
    show_heard();
    report({}, false);
}

const Track* Workspace::played_track() const {
    const auto& tracks = state.view.project->tracks;
    const auto found = std::ranges::find(tracks, state.selection.track, &Track::id);
    return found != tracks.end() && (!found->midi_output.device.empty() ||
           (!audio_only(found->instrument) && state.devices.resolve(found->instrument))) ? &*found : nullptr;
}

void Workspace::show_keys() {
    const auto* track = played_track();
    keys_button.show(roll.typing_keyboard, track ? juce::String(track->name) : juce::String(), pitch_name(roll.keyboard_base));
}

juce::String Workspace::build_details() {
    return "KJ " + juce::JUCEApplication::getInstance()->getApplicationVersion() + "\nCommit "
          + KJ_BUILD_COMMIT + "\n" + KJ_BUILD_CONFIGURATION + " / " + KJ_BUILD_STATE;
}

void Workspace::dispatch(int action) {
    if (state.opening) return;
    if (action == record_audio || action == record_midi || action == replace_midi) stop_original(); // A take plays the project as it is.
    try {
#ifdef _WIN32
        if (action == system_notifications) {
            set_notifications(!notifications.is_enabled());
            return;
        }
        if (action == live_enable) { live.start(); return; }
        if (action == live_disable) { stop_live(); return; }
        if (action == live_revoke) { live.revoke(); return; }
        if (action == live_review) { review_connection(); return; }
        if (action == live_review_import) { review_import(); return; }
        if (action == live_review_file) { review_file(); return; }
#endif
        if (action == new_project) {
            request_replace([this] {
                state.replace(Project{"Untitled", 120'000, 1, {}});
                report({}, false);
            });
        } else if (action >= recent_project && action < recent_project + RecentFiles::limit) {
            open_recent(action - recent_project);
        } else if (action == recover_unsaved) {
            find_unsaved_work(true);
        } else if (action == clear_recent) {
            recent.clear();
        } else if (action == open_project || action == recover_project) {
            request_close([this, recovering = action == recover_project] {
                const auto opened_from = state.view.revision;
                const auto generation = state.generation;
                const auto mode = recovering ? juce::FileBrowserComponent::canSelectDirectories
                                             : juce::FileBrowserComponent::canSelectFiles;
                file_dialog(juce::FileBrowserComponent::openMode | mode,
                            recovering ? "Select the project's .kj-recovery folder" : "Open KJ Project",
                            recovering ? "*" : "*.kj", recent.start(RecentFiles::Kind::projects, state.path), [this, opened_from, generation, recovering](auto file) {
                    if (recovering) {
                        const juce::String suffix = ".kj-recovery";
                        auto name = file.getFileName();
                        if (!name.endsWithIgnoreCase(suffix) || name.length() <= suffix.length()) {
                            report("Choose the recovery folder beside your project.");
                            return;
                        }
                        file = file.getSiblingFile(name.dropLastCharacters(suffix.length()));
                    }
                    if (state.generation != generation || state.view.revision != opened_from)
                        request_close([this, file] { open(file); });
                    else open(file);
                });
            });
        } else if (action == about) {
            juce::AlertWindow::showAsync(juce::MessageBoxOptions().withTitle("About KJ")
                .withMessage(build_details()).withButton("Close").withAssociatedComponent(this), [](int) {});
        }
        else if (action == rescan_plugins) rescan_project_plugins();
        else if (action == plugin_folders && plugin_host.folders.list) show_settings("Plug-ins");
        else if (action == sample_folders && sample_host.folders.list) show_settings("Samples");
        else if (action == plugin_report && plugin_host.show_report) plugin_host.show_report();
        else if (action == split_items) split_at_playhead();
        else if (action == save || action == save_as) save_action(action == save_as);
        else if (action == import_tracks) choose_assets({}, transport.position());
        else if (action == add_child) {
            show_mixer = false;
            resized();
            name_track(state.selection.track, ruler_height);
        }
        else if (action == import_audio) {
            show_mixer = show_instruments = show_library = false;
            show_assets = true;
            show_patterns = false;
            resized();
            assets.refresh();
            choose_assets();
        }
        else if (action == render_window) show_render();
        else if (action == render_to_audio) show_audio_render(state.selection.track.value, false);
        else if (action == export_reference_wave && !export_busy) {
            file_dialog(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                        "Export reference mono PCM16 WAV / 48 kHz", "*.wav", recent.start(RecentFiles::Kind::exports, state.path),
                        [this](const auto& f) { export_to(output_file(f, "wav"), false); });
        } else if (action == undo || action == redo) {
            if (!synchronize_device(false)) return;
            if (state.history_available(action == redo)) {
                rack.cancel(); roll.cancel(); arrangement.cancel();
                const auto step = state.step_name(action == redo);
                const bool switched = state.step_changes_music(action == redo);
                if (switched && (transport.recording() || pending_midi)) return report("Stop recording before changing the music");
                state.history(action == redo);
                report(juce::String(action == undo ? "Undone" : "Redone") +
                       (step.empty() ? "" : ": " + juce::String::fromUTF8(step.c_str())), false);
            }
        } else if (action == add_track) {
            // A new desktop track starts without an instrument; the musician chooses one when it needs one.
            const auto base = state.view.revision;
            std::vector<Command> commands{AddTrack{"Track " + std::to_string(state.view.project->tracks.size() + 1)}};
            const TrackId id{state.preview(commands, base, 1).created.front()};
            commands.emplace_back(RemoveInstrument{id});
            state.commit(commands, base);
            state.selection.choose({id}, {}, false);
            state.selection.piano = false;
            state.publish();
        } else if (action == play) {
            transport.toggle(sounding());
            timerCallback();
        } else if (action == stop) { transport.stop(); timerCallback(); }
        else if (action == go_start || action == go_end) {
            // Playback continues from the new position when it is running.
            if (arrangement.seek) arrangement.seek(action == go_start ? Tick{} : playback_extent(*state.view.project));
        }
        else if (action == record_midi) toggle_midi();
        else if (action == replace_midi && !transport.recording() && !pending_midi) replace_input = !replace_input;
        else if (action == recover_midi) finish_midi(true);
        else if (action == count_recording && !transport.recording()) transport.count_in = !transport.count_in;
        else if (action == punch_recording) set_recording_mode(RecordingMode::punch);
        else if (action == loop_recording) set_recording_mode(RecordingMode::loop);
        else if (action == record_audio) toggle_recording();
        else if (action == metronome_click) set_metronome(!transport.metronome.load());
        else if (action == devices) show_settings("Audio");
        else if (action == settings_view) show_settings(settings_section);
        else if (action == dark_theme) set_dark(!dark);
        else if (action == inspector_view) show_properties({146, menu.getBottom()});
        else if (action == instrument_view) show_instrument(state.selection.track);
        else if (action == mixer_view) {
            show_mixer = !show_mixer;
            if (show_mixer) {
                rack.cancel();
                mixer.refresh();
            }
            resized();
            if (isShowing()) {
                if (show_mixer) mixing.grabKeyboardFocus();
                else if (roll.isVisible() && state.selection.piano) roll.grabKeyboardFocus();
                else arrangement.grabKeyboardFocus();
            }
        }
        else if (action == mixer_dock) {
            dock_mixer = !dock_mixer;
            if (dock_mixer) {
                rack.cancel();
                mixer.refresh();
            }
            resized();
            if (isShowing()) arrangement.grabKeyboardFocus();
        }
        else if (action == layout_producer || action == layout_engineer) apply_layout(action == layout_producer ? 1 : 2);
        else if (action == track_taller || action == track_shorter) {
            if (state.selection.track.value) arrangement.resize_track(state.selection.track, action == track_taller);
        } else if (action == cycle_folder) {
            const auto selected = state.selection.track;
            if (arrangement.has_children(selected)) {
                arrangement.cycle_folder(selected);
                const auto now = arrangement.folder(selected);
                report(now == Arrangement::Folder::open ? "Folder expanded" : now == Arrangement::Folder::compact ? "Folder compacted"
                                                                                                                 : "Folder collapsed", false);
            }
            else if (selected.value) report("Select a track that has subtracks to change its folder view.", false);
        } else if (action == reset_track_layout) arrangement.reset_track_heights();
        else if (action == versions_view) show_versions();
        else if (action == relations_view) show_relations();
        else if (action == phase_view) show_phase();
        else if (action == split_time_selection || action == trim_time_selection || action == delete_time_selection)
            edit_time_selection(action);
        else if (action == glue_items) glue_selection();
        else if (action == next_take || action == previous_take) {
            if (show_mixer) mixer.step_sound(action == previous_take);
            else arrangement.step_version(action == previous_take);
        }
        else if (action == try_part_variant) {
            if (show_mixer) mixer.try_sound(mixer.chosen_channel());
            else arrangement.try_variant();
        }
        else if (action == implode_takes) {
            if (const auto count = arrangement.implode_takes())
                report("Imploded " + juce::String(static_cast<int>(count)) + (count == 1 ? " item" : " items") + " into takes", false);
        }
        else if (action == normalize_items) {
            if (const auto count = arrangement.normalize_selection(false))
                report("Normalized " + juce::String(static_cast<int>(count)) + (count == 1 ? " item" : " items") + " to 0 dBFS peak", false);
        }
        else if (action == group_items || action == ungroup_items) {
            if (const auto count = arrangement.group_selection(action == group_items))
                report((action == group_items ? "Grouped " : "Ungrouped ") + juce::String(static_cast<int>(count)) + " items", false);
        } else if (action == item_properties) {
            if (state.selection.regions.size() != 1) report("Select one audio item to edit its properties.", false);
            else {
                const auto at = arrangement.getMouseXYRelative();
                arrangement.item_properties(*state.selection.regions.begin(),
                    arrangement.getLocalBounds().contains(at) ? at : arrangement.getLocalBounds().getCentre());
            }
        }
        else if (action == save_checkpoint) {
            const auto name = "Checkpoint " + juce::Time::getCurrentTime().formatted("%Y-%m-%d %H:%M").toStdString();
            if (version_action([&](ProjectStorage&) { (void)state.name_moment(name, "desktop"); })) {
                report("Checkpoint saved  /  " + juce::String(name), false);
            }
        }
        else if (action == automation_view) {
            arrangement.cancel();
            arrangement.automation = !arrangement.automation;
            arrangement.layout_changed();
            report(arrangement.automation ? "Automation: click a track to add points, drag to move, double-click to remove, "
                                            "right-click to choose the parameter" : "Automation hidden", false);
        }
        else if (action == preview_automation) {
            set_preview_automation(!transport.auditions_follow_automation());
            report(transport.auditions_follow_automation() ? "Note and sample previews follow the volume automation at the playhead"
                                                           : "Previews follow only the master fader", false);
        }
        else if (action == automation_lanes_view) {
            arrangement.set_automation_lanes(!arrangement.automation_lanes);
            report(arrangement.automation_lanes ? "Automation lanes: click a lane to add points, drag to move, double-click to "
                                                  "remove, right-click a lane to show another parameter" : "Automation lanes hidden", false);
        }
        else if (action == conductor_view) {
            arrangement.conductor = !arrangement.conductor;
            resized();
            arrangement.grabKeyboardFocus();
        } else if (action == tempo_at_playhead || action == meter_at_playhead) {
            arrangement.conductor = true;
            resized();
            arrangement.timing_at_playhead(action == tempo_at_playhead);
        }
        else if (action == section_at_playhead) arrangement.section_at_playhead();
        else if (action == channel_rack) {
            if (!show_rack || show_mixer) show_channel_rack();
            else { rack.cancel(); show_rack = false; resized(); arrangement.grabKeyboardFocus(); }
        }
        else if (action == pattern_library) {
            show_patterns = show_mixer || !show_patterns;
            show_mixer = show_instruments = false;
            if (show_patterns) show_assets = show_library = false;
            resized();
            if (show_patterns) {
                const auto* source = state.selection.editing(*state.view.project).source;
                patterns.show(source ? source->id : SourceId{});
            } else grabKeyboardFocus();
        } else if (action == assets_view) {
            show_assets = show_mixer || !show_assets;
            show_mixer = show_instruments = false;
            if (show_assets) show_patterns = show_library = false;
            else transport.cancel_audition();
            resized();
            assets.refresh();
        } else if (action == library_view && sounds) {
            show_library = show_mixer || !show_library;
            show_mixer = show_instruments = false;
            if (show_library) show_patterns = show_assets = false;
            else transport.cancel_audition();
            resized();
        } else if (action == piano_view) {
            show_piano = show_mixer || !show_piano;
            show_mixer = false;
            if (!show_piano) { state.selection.piano = false; arrangement.grabKeyboardFocus(); }
            resized();
        } else if (action == zoom_in || action == zoom_out) {
            if (state.selection.piano && show_piano) {
                roll.zoom_at_cursor(action == zoom_in ? 1.3 : 1 / 1.3);
            } else {
                arrangement.zoom_at_cursor(action == zoom_in ? 1.3 : 1 / 1.3);
            }
        } else if (action == typing_keys) {
            roll.set_typing_keyboard(!roll.typing_keyboard);
        } else if (action == record_keys) {
            if (transport.midi_pass()) report("Stop the MIDI take before entering steps.");
            else roll.set_recording(!roll.recording);
            if (roll.isVisible()) {
                state.selection.piano = true;
                roll.grabKeyboardFocus();
            }
        } else if (action == toggle_snap) {
            snap.setSelectedId(snap.getSelectedId() == 5 ? snap_restore : 5, juce::sendNotificationSync);
            report(snap.getSelectedId() == 5 ? "Snap off" : snap.getText() + " on", false);
        } else if (action == cut_items || ((action == copy_notes || action == paste_notes) && !state.selection.piano)) {
            if (action == paste_notes) paste_items();
            else copy_items(action == cut_items);
        } else edit_selection(action);
    } catch (const std::exception& e) { report(error_text(e)); }
}

void Workspace::select_track(TrackId id) {
    state.selection.choose(id, {}, false);
    state.selection.piano = false;
    state.publish();
    arrangement.reveal(id);
}

void Workspace::name_track(TrackId parent, int y) {
    const auto base = state.view.revision;
    const auto generation = state.generation;
    track_name.setTitle(parent.value ? "New subtrack name" : "New track name");
    track_name.setText((parent.value ? "Subtrack " : "Track ") +
                       juce::String(static_cast<int>(state.view.project->tracks.size() + 1)), false);
    track_name.setBounds(arrangement.getX() + 3, arrangement.getY() + std::clamp(y, 0,
        std::max(0, arrangement.getHeight() - 30)), header_width - 6, 29);
    track_name.onReturnKey = [this, parent, base, generation] {
        if (generation != state.generation) return;
        try {
            const auto title = track_name.getText().trim().toStdString();
            std::vector<Command> commands{parent.value ? Command{AddChildTrack{parent, title}} : Command{AddTrack{title}}};
            const TrackId id{state.preview(commands, base, 1).created.front()};
            commands.emplace_back(RemoveInstrument{id});
            state.commit(commands, base);
            track_name.setVisible(false);
            select_track({id});
            arrangement.grabKeyboardFocus();
        } catch (const std::exception& e) { report(error_text(e)); }
    };
    track_name.onEscapeKey = [this] { track_name.setVisible(false); arrangement.grabKeyboardFocus(); };
    track_name.onFocusLost = [this] { track_name.setVisible(false); };
    track_name.setVisible(true);
    track_name.toFront(true);
    track_name.grabKeyboardFocus();
    track_name.selectAll();
}

void Workspace::apply_layout(int preset) {
    // Presets only change presentation. Project, selection, transport and history stay untouched.
    rack.cancel();
    show_mixer = false;
    show_instruments = show_library = false;
    if (preset == 1) {
        // Producer: pattern browser, channel rack and piano roll; the mixer stays one shortcut away.
        dock_mixer = false;
        show_patterns = true;
        show_assets = false;
        show_piano = true;
        arrangement.conductor = false;
        layout_choice.setSelectedId(1, juce::dontSendNotification);
        show_channel_rack();
    } else {
        // Sound Engineer: audio assets, arrangement and a tall docked mixer for recording, mixing and mastering.
        dock_mixer = true;
        dock_height = std::max(dock_height, getHeight() * 2 / 5);
        show_patterns = false;
        show_assets = true;
        show_rack = false;
        show_piano = false;
        layout_choice.setSelectedId(2, juce::dontSendNotification);
        mixer.refresh();
        resized();
        arrangement.grabKeyboardFocus();
    }
    if (preferences) preferences->setValue("workspaceLayout", preset);
    report(preset == 1 ? "Producer layout" : "Sound Engineer layout", false);
}

void Workspace::show_channel_rack() {
    show_rack = true;
    show_mixer = false;

    if (!state.selection.pattern.value && !state.view.project->patterns.empty()) {
        const auto& pattern = state.view.project->patterns.front();
        state.selection.pattern = pattern.id;
        if (!pattern.lanes.empty()) state.selection.pattern_lane = pattern.lanes.front().id;
    }
    resized();
    rack.refresh();
    rack_window.toFront(false);
    rack.grabKeyboardFocus();
}

void Workspace::start_live() {
#ifdef _WIN32
    if (preferences && stored_flag(*preferences, "localAccessAtStart", false)) dispatch(live_enable);
#endif
}

void Workspace::stop_live() {
#ifdef _WIN32
    live.stop();
#endif
}

#ifdef _WIN32
namespace {
constexpr auto allow_all_label = "Allow All in This Session";
constexpr int allow_all_button = 3;
constexpr auto pending_editors_choice = "pending-editors";
using FileKind = LiveSession::FileRequest::Kind;
// How one kind of file request reads in its alert, its dialog and the native file dialog.
struct FileTexts { const wchar_t* alert; const char *title, *asks, *button, *chooser, *extension; };
FileTexts file_texts(FileKind kind) {
    switch (kind) {
    case FileKind::wave: return {L" asks to export audio from ", "Allow Audio Export?", "export audio from ", "Export", "Export stereo PCM16 WAV", "wav"};
    case FileKind::tracks: return {L" asks to export separate tracks from ", "Allow Audio Export?", "export separate tracks from ", "Export", "", ""};
    case FileKind::versions: return {L" asks to export versions of ", "Allow Audio Export?", "export several versions of ", "Export", "", ""};
    case FileKind::preset_export: return {L" asks to export a preset from ", "Allow preset export?", "export a preset from ", "Export", "Export Preset File", ""};
    case FileKind::preset_import: return {L" asks to import a preset file into ", "Allow preset import?", "import a preset file into the preset library, from ", "Import", "", ""};
    case FileKind::save: break;
    }
    return {L" asks to save a new file of ", "Allow Save As?", "save a new project file from ", "Save", "Save KJ Project", "kj"};
}

constexpr auto allow_all_note = "\n\nAllow All in This Session also stops KJ from asking about this client's later "
                                "imports, saves and exports, until the project closes or the client disconnects. KJ still asks once where the "
                                "first file of a project that was never saved goes.";
} // namespace

void Workspace::set_notifications(bool value) {
    notifications.enable(value);
    if (preferences) preferences->setValue("systemNotifications", value);
}

// A footer button while a request waits for the musician. It only opens the review dialog.
void Workspace::update_notifications() {
    const auto access = live.pending();
    const auto audio = live.pending_import();
    const bool background = !isShowing() || !juce::Process::isForegroundProcess();
    if (access) notifications.connection(access->ticket, background, juce::String(access->label).toWideCharPointer(),
                                          juce::String(state.display_name()).toWideCharPointer());
    else notifications.connection({}, background);
    if (audio) notifications.audio_import(audio->id, background, juce::String(audio->label).toWideCharPointer(),
                                          audio->files.size());
    else notifications.audio_import({}, background);
    const auto file = live.pending_file();
    if (file) notifications.file(file->id, background, juce::String(file->label).toWideCharPointer(), file_texts(file->kind).alert,
                                 juce::String(state.display_name()).toWideCharPointer());
    else notifications.file({}, background);
    if (const auto refusal = notifications.refresh()) report(juce::String(*refusal));

    if (connection_dialog && (!access || access->ticket != prompted_ticket)) {
        connection_dialog->exitModalState(0);
        connection_dialog = nullptr;
    }
    if (import_dialog && (!audio || audio->id != prompted_import_id)) {
        import_dialog->exitModalState(0);
        import_dialog = nullptr;
    }
    if (file_review && (!file || file->id != prompted_file_id)) {
        file_review->exitModalState(0);
        file_review = nullptr;
    }
    if (const auto click = notifications.clicked()) {
        activate_main_window();
        if (state.opening) return; // The footer and Session menu offer the request once the project is ready.
        if (*click == RequestNotifications::Review::connection) review_connection();
        if (*click == RequestNotifications::Review::audio_import) review_import();
        if (*click == RequestNotifications::Review::file) review_file();
    } else if (isShowing() && !state.opening && audio && audio->id != prompted_import_id && !connection_dialog) {
        review_import();
    }
}

void Workspace::show_live_request() {
    const bool connection = live.pending().has_value();
    const bool importing = live.pending_import().has_value();
    const auto file = live.pending_file();
    const bool waiting = connection || importing || file;
    if (waiting) live_request.setButtonText(connection ? "Review Connection" : importing ? "Review Audio Import"
                                            : file->kind == LiveSession::FileRequest::Kind::preset_import ? "Review Preset Import"
                                            : file->kind == LiveSession::FileRequest::Kind::save ? "Review Save" : "Review Export");
    if (live_request.isVisible() == waiting) return;
    live_request.setVisible(waiting);
    resized();
}

// #245: names the plug-in window that keeps an agent from going on, for as long as it does.
void Workspace::show_editor_wait() {
    const auto wait = live.waiting_editors();
    const bool shown = wait.has_value();
    juce::String text;
    if (shown) {
        juce::StringArray names;
        for (const auto& editor : wait->editors) names.add(juce::String::fromUTF8(state.describe_editor(editor).c_str()));
        text = juce::String::fromUTF8(wait->label.c_str()) + " waits for " + names.joinIntoString(" and ");
    }
    if (editor_wait.isVisible() == shown && editor_wait.getText() == text) return;
    editor_wait.setText(text, juce::dontSendNotification);
    editor_wait.setTooltip(text + ". This window has changes that are not in the project.");
    for (auto* part : std::initializer_list<juce::Component*>{&editor_wait, &editor_wait_apply, &editor_wait_close}) part->setVisible(shown);
    resized();
}

void Workspace::settle_editors(bool close) {
    const auto wait = live.waiting_editors();
    if (!wait) return;
    for (const auto& editor : wait->editors) {
        const bool effect = editor.slot != 0;
        const bool stalled = editor.phase == EditorPhase::unresponsive;
        if (close || stalled) request_editor_close(effect, stalled); // Asks before it discards.
        else if (!synchronize_editor(effect ? fx_session : editor_session, effect)) return; // Already reported.
    }
    if (state.pending_editors().empty()) live.editors_settled();
    show_editor_wait();
}

void Workspace::show_script() {
    // The status names a run after the same short time, so quick ones do not flicker.
    const auto run = live.running_script();
    const bool shown = run && run->elapsed > LiveSession::script_shown_after;
    if (script_stop.isVisible() == shown) return;
    script_stop.setVisible(shown);
    resized();
}

void Workspace::review_connection() {
    const auto request = live.pending();
    if (!request) return;
    if (connection_dialog) { connection_dialog->toFront(true); return; }
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    auto dialog = std::make_unique<juce::AlertWindow>("Allow local session access?",
        juce::String(request->label) + " (local process " + juce::String(request->pid) +
            ") requests access to " + juce::String(state.display_name()) +
            (request->scopes ? ". The client supplied its name.\n\n" + request->scope_description()
                             : ". The client supplied its name. Edit access includes reading and undoing project changes.") +
            "\n\nReading and editing include running scripts, which can reach only this project."
            "\n\nAccess lasts 30 minutes, and KJ asks before every import, new project file and export."
            "\n\nAllow All in This Session gives this client every permission, including saving, exporting and replacing the "
            "working music with a saved version. KJ stops asking until the project closes or the client disconnects, except once "
            "for where the first file of a project that was never saved goes.",
        juce::MessageBoxIconType::WarningIcon, this);
    if (request->scopes) dialog->addButton("Allow", 1);
    else {
        dialog->addButton("Read Only", 1);
        dialog->addButton("Read and Edit", 2);
    }
    dialog->addButton(allow_all_label, allow_all_button);
    dialog->addButton("Deny", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    prompted_ticket = request->ticket;
    connection_dialog = dialog.get();
    dialog.release()->enterModalState(true, juce::ModalCallbackFunction::create([guard, ticket = request->ticket](int button) {
            if (!guard) return;
            const auto current = guard->live.pending();
            if (!current || current->ticket != ticket) return;
            try {
                if (button == allow_all_button) guard->live.allow_all(ticket);
                else guard->live.decide(ticket, button == 1 || button == 2, button == 2);
            }
            catch (const std::exception& error) { guard->report(error_text(error)); }
        }), true);
}

void Workspace::review_import() {
    const auto request = live.pending_import();
    if (!request) return;
    if (import_dialog) { import_dialog->toFront(true); return; }
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    const auto text = [](const std::string& value) { return juce::String::fromUTF8(value.data(), static_cast<int>(value.size())); };
    const auto size_text = [](std::uint64_t bytes) {
        auto size = juce::String(static_cast<juce::int64>(bytes)) + " bytes";
        if (bytes >= 1024u * 1024u) size += " (" + juce::String(static_cast<double>(bytes) / (1024.0 * 1024.0), 2) + " MiB)";
        else if (bytes >= 1024u) size += " (" + juce::String(static_cast<double>(bytes) / 1024.0, 1) + " KiB)";
        return size;
    };
    const auto& files = request->files;
    const auto count = juce::String(files.size());
    auto message = juce::String(request->label) + " (local process " + juce::String(request->pid) + ") requests to import " +
        (files.size() == 1 ? juce::String("a local audio file") : count + " local audio files") + " into " +
        juce::String(state.display_name()) + ".";
    juce::String list;
    if (files.size() == 1) {
        const auto& file = files.front();
        message += "\n\nPath: " + text(file.path) + "\nSize: " + size_text(file.bytes) + "\nFormat: " +
            juce::String(file.format) + "\nAsset name: " + text(file.name);
    } else {
        message += "\n\nTotal size: " + size_text(request->bytes()) + ". Your answer applies to every file below.";
        for (std::size_t i = 0; i < files.size(); ++i)
            list += juce::String(i + 1) + ". " + text(files[i].name) + "  /  " + juce::String(files[i].format) + "  /  " +
                size_text(files[i].bytes) + "\n" + text(files[i].path) + "\n";
    }
    message += allow_all_note;
    auto dialog = std::make_unique<juce::AlertWindow>(
        files.size() == 1 ? juce::String("Allow audio file import?") : "Allow import of " + count + " audio files?", message,
        juce::MessageBoxIconType::WarningIcon, this);
    if (list.isNotEmpty()) dialog->addTextBlock(list); // Scrolls when the list is long.
    dialog->addButton("Allow", 1);
    dialog->addButton(allow_all_label, allow_all_button);
    dialog->addButton("Deny", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    prompted_import_id = request->id;
    import_dialog = dialog.get();
    dialog.release()->enterModalState(true, juce::ModalCallbackFunction::create([guard, id = request->id](int button) {
            if (!guard) return;
            const auto current = guard->live.pending_import();
            if (!current || current->id != id) return;
            try {
                if (button == allow_all_button) guard->live.allow_all(id);
                else guard->live.decide_import(id, button == 1);
            }
            catch (const std::exception& error) { guard->report(error_text(error)); }
        }), true);
}

// ADR-051: the client proposed a file name only. The musician accepts the shown destination or picks another one.
void Workspace::review_file() {
    const auto request = live.pending_file();
    if (!request) return;
    if (file_review) { file_review->toFront(true); return; }
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    const auto file = juce_path(request->path);
    const auto texts = file_texts(request->kind);
    auto message = juce::String(request->label) + " (local process " + juce::String(request->pid) + ") requests to " +
        texts.asks + juce::String(state.display_name()) +
        (request->folder() ? ".\n\nNew folder: " : ".\n\nFile: ") + file.getFileName() + "\nFolder: " + file.getParentDirectory().getFullPathName();
    const bool preset = request->kind == FileKind::preset_export || request->kind == FileKind::preset_import;
    if (request->new_folder) message += "\n\nThis project was never saved. KJ creates this folder for it, and later files go there too.";
    if (request->kind == FileKind::save) message += "\n\nThe new file becomes the open project.";
    else message += (preset ? "\nPreset: " : "\nContent: ") + juce::String::fromUTF8(request->content.c_str());
    if (!request->editors.empty()) {
        message += "\n\nThese plug-in windows have changes that are not in the project:";
        for (const auto& editor : request->editors) message += "\n" + juce::String::fromUTF8(state.describe_editor(editor).c_str());
    }
    message += allow_all_note;
    auto dialog = std::make_unique<juce::AlertWindow>(texts.title, message,
        juce::MessageBoxIconType::WarningIcon, this);
    if (!request->editors.empty())
        dialog->addComboBox(pending_editors_choice, {"Apply the changes, then export", "Export without the changes"}, "Changes not in the project");
    dialog->addButton(texts.button, 1);
    dialog->addButton(allow_all_label, allow_all_button);
    if (request->kind != FileKind::preset_import) dialog->addButton("Choose Location...", 2);
    dialog->addButton("Deny", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    prompted_file_id = request->id;
    file_review = dialog.get();
    juce::Component::SafePointer<juce::ComboBox> choice = dialog->getComboBoxComponent(pending_editors_choice);
    dialog.release()->enterModalState(true, juce::ModalCallbackFunction::create([guard, choice, request = *request](int button) {
            if (!guard) return;
            const auto current = guard->live.pending_file();
            if (!current || current->id != request.id) return;
            // The dialog still exists while its callback runs.
            if (button != 0 && choice && choice->getSelectedItemIndex() == 0) {
                try { guard->live.apply_editors(request.id); }
                catch (const std::exception& error) {
                    guard->report(error_text(error));
                    guard->prompted_file_id.clear(); // Asks again.
                    return;
                }
            }
            if (button == 2) guard->choose_file(request);
            else if (button == allow_all_button) {
                try { guard->live.allow_all(request.id); }
                catch (const std::exception& error) { guard->report(error_text(error)); }
            } else guard->decide_file(request.id, button == 1);
        }), true);
}

// Closing the native dialog leaves the request open. The footer button shows it again until it expires.
void Workspace::choose_file(const LiveSession::FileRequest& request) {
    if (request.folder()) {
        file_dialog(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                    "Choose where to create the folder", {}, juce_path(request.path.parent_path()),
                    [this, id = request.id, name = request.path.filename()](const juce::File& parent) {
            const auto text = name.u8string();
            try { decide_file(id, true, available_folder(file_path(parent), {text.begin(), text.end()}), false); }
            catch (const std::exception& error) { report(error_text(error)); }
        });
        return;
    }
    const auto texts = file_texts(request.kind);
    const auto extension = *texts.extension ? std::string(texts.extension)
                                            : juce_path(request.path).getFileExtension().trimCharactersAtStart(".").toStdString();
    file_dialog(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                juce::FileBrowserComponent::warnAboutOverwriting,
                texts.chooser, juce::String("*." + extension),
                juce_path(request.path), [this, id = request.id, extension](const juce::File& selected) {
        const auto file = output_file(selected, extension.c_str());
        // The dialog confirmed replacing the selected name only, before the extension was added.
        decide_file(id, true, file_path(file), file == selected);
    });
}

void Workspace::decide_file(const std::string& id, bool allow, const std::filesystem::path& chosen, bool replace) {
    try { live.decide_file(id, allow, chosen, replace); }
    catch (const std::exception& error) { report(error_text(error)); }
}
#endif

void Workspace::request_close(std::function<void()> continuation) {
    if (transport.midi_pass()) {
        transport.pause();
        finish_midi();
        if (transport.midi_pass()) {
            juce::Timer::callAfterDelay(20, [guard = juce::Component::SafePointer<Workspace>(this), next = std::move(continuation)]() mutable {
                if (guard) guard->request_close(std::move(next));
            });
            return;
        }
    }
    if (pending_midi) {
        const auto guard = juce::Component::SafePointer<Workspace>(this);
        juce::AlertWindow::showAsync(juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::WarningIcon)
            .withTitle("Uncommitted MIDI take")
            .withMessage("Return to the project and choose Audio > Recover MIDI as New Clip, or discard the take.")
            .withButton("Discard Take").withButton("Return to Project"), [guard, next = std::move(continuation)](int answer) mutable {
                if (guard && answer == 1) {
                    guard->pending_midi.reset();
                    guard->request_close(std::move(next));
                }
            });
        return;
    }
    settle_takes();
    if (!synchronize_device(true)) {
        const auto stalled = [](const EditorSession& editor) {
            return editor.phase && editor.phase() == EditorPhase::unresponsive;
        };
        if (stalled(editor_session) || stalled(fx_session)) {
            request_editor_close(!stalled(editor_session), true,
                [this, continuation = std::move(continuation)]() mutable { request_close(std::move(continuation)); });
        }
        return;
    }
    if (!state.dirty()) { continuation(); return; }
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    if (cancelled_save_prompts) { ++*cancelled_save_prompts; return; }
#endif
    if (autosaver) autosaver->protect(state); // The computer may shut down before anyone answers.
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    juce::AlertWindow::showAsync(juce::MessageBoxOptions()
        .withIconType(juce::MessageBoxIconType::WarningIcon)
        .withTitle("Save changes?")
        .withMessage("Save your changes to " + juce::String(state.display_name()) + " before closing it.")
        .withButton("Save").withButton("Discard").withButton("Cancel").withAssociatedComponent(this),
        [guard, continuation = std::move(continuation)](int button) {
            if (!guard) return;
            if (button == 1) guard->save_action(false, continuation);
            else if (button == 2) continuation();
        });
}

void Workspace::request_replace(std::function<void()> continuation) {
    if (transport.midi_pass() || pending_midi) { request_close(std::move(continuation)); return; }
    settle_takes();
    // A pending editor checkpoint may itself be the first unsaved change.
    if (!synchronize_device(true)) return;
    const auto& project = *state.view.project;
    const bool empty = project.master_inserts.empty() && project.tracks.empty() && project.assets.empty() &&
                       project.patterns.empty() && project.groups.empty();
    if (state.dirty() || empty) { request_close(std::move(continuation)); return; }
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    if (scripted_replace) {
        if (*scripted_replace == 1) continuation();
        return;
    }
#endif
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    juce::AlertWindow::showAsync(juce::MessageBoxOptions()
        .withIconType(juce::MessageBoxIconType::QuestionIcon)
        .withTitle("Start a new project?")
        .withMessage("Close " + juce::String(state.display_name()) + " and start an empty project.")
        .withButton("New Project").withButton("Cancel").withAssociatedComponent(this),
        [guard, continuation = std::move(continuation)](int button) {
            if (guard && button == 1) continuation();
        });
}

void Workspace::split_at_playhead() {
    const auto& project = *state.view.project;
    const auto at = transport.position();
    auto& chosen = state.selection;
    const bool any = !chosen.clips.empty() || !chosen.regions.empty();
    std::vector<Command> commands;
    for (const auto& track : project.tracks) {
        // With nothing selected, split what lies under the playhead on the selected track, or on every track.
        const bool scoped = any || !chosen.track.value || chosen.track == track.id;
        if (!scoped) continue;
        for (const auto& clip : track.clips)
            if ((!any || chosen.clips.contains(clip.id)) && clip.start.value < at.value && at.value < clip.start.value + clip.length.value)
                commands.emplace_back(SplitClip{clip.id, at});
        for (const auto& region : track.regions) {
            if (any && !chosen.regions.contains(region.id)) continue;
            if (region.start.value < at.value && at.value < region_end(project, region).value)
                commands.emplace_back(SplitAudioRegion{region.id, at});
        }
    }
    if (commands.empty()) { report("Nothing to split at the playhead.", false); return; }
    rack.cancel(); roll.cancel(); arrangement.cancel();
    state.commit(commands, state.view.revision);
    report("Split " + juce::String(commands.size()) + (commands.size() == 1 ? " item" : " items"), false);
}

// Splits items at the time selection edges, then keeps or removes the pieces inside it as one undo step.
// The scope matches Split at Playhead: selected items, else the selected track, else every track.
void Workspace::edit_time_selection(int action) {
    if (!arrangement.time_selection) { report("Drag in the ruler to make a time selection.", false); return; }
    const auto [from, to] = *arrangement.time_selection;
    const auto* project = state.view.project.get();
    const auto& chosen = state.selection;
    const bool any = !chosen.clips.empty() || !chosen.regions.empty();
    struct Span { std::uint64_t id; bool clip; std::int64_t start, end; };
    std::vector<Span> items;
    std::set<std::uint64_t> before;
    for (const auto& track : project->tracks) {
        const bool scoped = any || !chosen.track.value || chosen.track == track.id;
        for (const auto& clip : track.clips) {
            before.insert(clip.id.value);
            if (scoped && (!any || chosen.clips.contains(clip.id)))
                items.push_back({clip.id.value, true, clip.start.value, clip.start.value + clip.length.value});
        }
        for (const auto& region : track.regions) {
            before.insert(region.id.value);
            if (scoped && (!any || chosen.regions.contains(region.id)))
                items.push_back({region.id.value, false, region.start.value, region_end(*project, region).value});
        }
    }
    std::vector<Command> splits;
    std::set<std::uint64_t> touched;
    for (const auto& item : items) {
        const bool overlaps = item.start < to.value && item.end > from.value;
        // Only explicitly selected items that lie wholly outside are removed by Trim.
        if (!overlaps && !(any && action == trim_time_selection)) continue;
        touched.insert(item.id);
        // The head keeps its ID, so split at the later edge first.
        for (const auto at : {to, from})
            if (item.start < at.value && at.value < item.end) {
                if (item.clip) splits.emplace_back(SplitClip{{item.id}, at});
                else splits.emplace_back(SplitAudioRegion{{item.id}, at});
            }
    }
    if (touched.empty()) { report("No items in the time selection.", false); return; }
    rack.cancel(); roll.cancel(); arrangement.cancel();
    try {
        const bool split = !splits.empty();
        if (split) state.commit(splits, state.view.revision);
        if (action == split_time_selection) {
            report("Split " + juce::String(static_cast<int>(splits.size())) + " times at the time selection", false);
            return;
        }
        std::vector<Command> removals;
        project = state.view.project.get();
        const auto pick = [&](std::uint64_t id, std::int64_t start, std::int64_t end) {
            if (!touched.contains(id) && before.contains(id)) return false;
            const bool inside = start >= from.value && end <= to.value;
            return action == trim_time_selection ? !inside : inside;
        };
        for (const auto& track : project->tracks) {
            for (const auto& clip : track.clips)
                if (pick(clip.id.value, clip.start.value, clip.start.value + clip.length.value)) removals.emplace_back(RemoveClip{clip.id});
            for (const auto& region : track.regions)
                if (pick(region.id.value, region.start.value, region_end(*project, region).value))
                    removals.emplace_back(RemoveAudioRegion{region.id});
        }
        if (!removals.empty()) {
            if (split) state.amend(removals);
            else state.commit(removals, state.view.revision);
        }
        state.selection.clips.clear();
        state.selection.regions.clear();
        state.selection.clip = {};
        state.publish();
        report(action == trim_time_selection ? "Trimmed items to the time selection" : "Deleted the time selection contents", false);
    } catch (const std::exception& e) {
        report(error_text(e));
    }
}

void Workspace::request_app_close(std::function<void()> continuation) {
    if (close_after_export) return;
    request_close([this, continuation = std::move(continuation)]() mutable {
        close_after_export = std::move(continuation);
        setEnabled(false);
        if (autosaver) autosaver->close();
        close_instrument();
#ifdef _WIN32
        live.stop();
#endif
        transport.begin_shutdown();
        if (active_export || active_render || active_compare) cancel_wave_export();
    });
}

void Workspace::open_recent(int index) {
    const auto path = recent.projects()[index];
    if (path.isEmpty()) return;
    const juce::File file(path);
    if (!file.existsAsFile()) {
        const auto guard = juce::Component::SafePointer<Workspace>(this);
        juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::WarningIcon)
            .withTitle("Project not found")
            .withMessage(file.getFileName() + " is no longer in " + file.getParentDirectory().getFullPathName() +
                         ".\n\nIt may have been moved, renamed or deleted, or its drive is not connected.")
            .withButton("Remove from List").withButton("Keep").withAssociatedComponent(this),
            [guard, path](int button) { if (guard && button == 1) guard->recent.remove(path); });
        return;
    }
    request_close([this, file] { open(file); });
}

void Workspace::file_dialog(int file_flags, juce::String title, juce::String wildcard, juce::File location,
                            std::function<void(const juce::File&)> continuation) {
    if (chooser) return;
    if (location == juce::File{}) location = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
    chooser = std::make_unique<juce::FileChooser>(std::move(title), location, std::move(wildcard));
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    chooser->launchAsync(file_flags, [guard, continuation = std::move(continuation)](const juce::FileChooser& f) {
        if (!guard) return;
        auto file = f.getResult();
        juce::MessageManager::callAsync([guard, continuation, file] {
            if (!guard) return;
            guard->chooser.reset();
            if (file != juce::File{}) {
                try { continuation(file); } catch (const std::exception& e) { guard->report(error_text(e)); }
            }
        });
    });
}

void Workspace::save_project_to(const std::filesystem::path& destination, std::function<void()> continuation) {
    if (!synchronize_device(false)) return;
    try {
        state.save(destination);
        report("Saved  /  " + juce_path(destination).getFileName(), false);
        if (continuation) continuation();
    } catch (const std::exception& e) { report(error_text(e)); }
}

void Workspace::save_action(bool choose, std::function<void()> continuation) {
    if (!choose && !state.save_as_required()) {
        save_project_to(state.path, std::move(continuation));
        return;
    }
    const auto generation = state.generation;
    file_dialog(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                juce::FileBrowserComponent::warnAboutOverwriting, "Save KJ Project", "*.kj",
                state.path.empty() ? recent.start(RecentFiles::Kind::projects, {}) : juce_path(state.path),
                [this, generation, continuation = std::move(continuation)](const auto& f) {
        if (state.generation != generation) {
            report("Save canceled because the open project changed. Open Save As again to choose a file.");
            return;
        }
        save_project_to(file_path(output_file(f, "kj")), continuation);
    });
}

void Workspace::show_read_only(const std::filesystem::path& path, Project saved, juce::String reason) {
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    const auto generation = state.generation;
    const auto revision = state.view.revision;
    juce::AlertWindow::showAsync(juce::MessageBoxOptions()
        .withIconType(juce::MessageBoxIconType::WarningIcon).withTitle("Open read-only?")
        .withMessage(reason + "\n\nYou can play the saved version and use Save As to keep a separate copy.")
        .withButton("Open Read-Only").withButton("Cancel").withAssociatedComponent(this),
        [guard, path, generation, revision, saved = std::move(saved)](int button) mutable {
            if (!guard || button != 1) return;
            if (guard->state.generation != generation || guard->state.view.revision != revision) {
                guard->report("The current project changed. Open the file again.");
                return;
            }
            guard->state.replace(std::move(saved), path);
            guard->report("Opened read-only  /  Use Save As for a separate copy", false);
        });
}

void Workspace::show_recovery(std::shared_ptr<ProjectStorage> owner, bool has_saved) {
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    const auto generation = state.generation;
    const auto revision = state.view.revision;
    auto dialog = std::make_unique<juce::AlertWindow>("Recover an interrupted save?",
        has_saved ? "KJ found a complete newer version. Recover it, keep the saved version and discard the newer one, "
                    "or save the newer version to a separate file."
                  : "KJ found a complete project from an interrupted first save.",
        juce::MessageBoxIconType::WarningIcon, this);
    dialog->addButton("Recover Newer Version", 1);
    if (has_saved) {
        dialog->addButton("Keep Saved Version", 2);
        dialog->addButton("Preserve Both...", 3);
    }
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    dialog.release()->enterModalState(true, juce::ModalCallbackFunction::create(
        [guard, owner = std::move(owner), generation, revision](int button) {
            if (!guard || button == 0) return;
            if (guard->state.generation != generation || guard->state.view.revision != revision) {
                guard->report("The current project changed. Open the file again.");
                return;
            }
            try {
                if (button == 3) {
                    guard->file_dialog(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                        "Save recovered version as a new project", "*.kj", juce_path(owner->path()).getParentDirectory(),
                        [guard, owner, generation, revision](const auto& file) {
                            if (!guard || guard->state.generation != generation || guard->state.view.revision != revision)
                                return;
                            const auto path = file_path(output_file(file, "kj"));
                            owner->copy_candidate(path);
                            (void)owner->keep_saved();
                            guard->open(juce_path(path));
                        });
                    return;
                }
                auto project = button == 1 ? owner->publish_candidate() : owner->keep_saved();
                guard->state.replace(std::move(project), owner->path(), owner);
                guard->report(button == 1 ? "Recovered the newer version" : "Opened the last saved version", false);
            } catch (const std::exception& e) { guard->report(error_text(e)); }
        }), true);
}

void Workspace::export_to(const juce::File& file, bool stereo) {
    if (export_busy) return;
    auto destination = select_wave_destination(file_path(file), state.path);
    recent.use_folder(RecentFiles::Kind::exports, file.getParentDirectory());
    if (!destination.exists()) {
        start_wave_export(std::move(destination), stereo, false);
        return;
    }
    confirm_replace(destination, [this, destination, stereo] { start_wave_export(destination, stereo, true); });
}

void Workspace::confirm_replace(const WaveDestination& destination, std::function<void()> proceed) {
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    juce::AlertWindow::showAsync(juce::MessageBoxOptions()
        .withIconType(juce::MessageBoxIconType::WarningIcon)
        .withTitle("Replace existing output?")
        .withMessage(juce_path(destination.path()).getFileName() + " will be replaced after the export completes.")
        .withButton("Replace").withButton("Cancel").withAssociatedComponent(this),
        [guard, proceed = std::move(proceed)](int button) {
            if (!guard || button != 1) return;
            try { proceed(); }
            catch (const std::exception& error) { guard->report(error_text(error)); }
        });
}

void Workspace::start_wave_export(WaveDestination destination, bool stereo, bool replace) {
    if (export_busy || close_after_export || !synchronize_device(false)) return;
    run_wave_export(std::move(destination), state.view.project, {48'000, {}, stereo, &transport.domain()}, replace);
}

std::shared_ptr<WaveExportTask> Workspace::run_wave_export(WaveDestination destination, std::shared_ptr<const Project> snapshot,
                                                           RenderConfig config, bool replace,
                                                           const WaveExportOptions& options) {
    const auto path = destination.path();
    const auto format = config.production_stereo ? "Stereo WAV, " + describe_wave_options(options) : std::string("Reference mono PCM16 WAV");
    return run_export(path, snapshot, config, format,
        [destination = std::move(destination), snapshot, config, replace, options, devices = state.devices](WaveExportTask& task, const auto& progress) {
            task.outcome.result = kj::export_wave(*snapshot, config, devices, destination, replace, task.control, progress, {}, options);
        });
}

std::shared_ptr<WaveExportTask> Workspace::run_track_export(const std::filesystem::path& folder, std::shared_ptr<const Project> snapshot,
                                                            RenderConfig config, const TrackExportOptions& options) {
    const auto format = describe_track_export(plan_track_export(*snapshot, options), options) + ", " + describe_wave_options(options.wave);
    return run_export(folder, snapshot, config, format,
        [folder, snapshot, config, options, devices = state.devices](WaveExportTask& task, const auto& progress) {
            task.outcome.tracks = kj::export_tracks(*snapshot, config, devices, folder, task.control, options, progress);
        });
}

std::shared_ptr<WaveExportTask> Workspace::run_version_export(const std::filesystem::path& folder, std::shared_ptr<const Project> snapshot,
                                                              RenderConfig config, const std::vector<VariantId>& variants,
                                                              const WaveExportOptions& options) {
    const auto count = chosen_versions(*snapshot, variants).size();
    const auto format = std::to_string(count) + (count == 1 ? " version, " : " versions, ") + describe_wave_options(options);
    return run_export(folder, snapshot, config, format,
        [folder, snapshot, config, variants, options, song = state.display_name(), devices = state.devices](WaveExportTask& task, const auto& progress) {
            task.outcome.versions = kj::export_versions(versions_to_export(*snapshot, variants, devices), config, devices, folder, song,
                                                        task.control, options, progress);
        });
}

std::shared_ptr<WaveExportTask> Workspace::run_export(const std::filesystem::path& path, std::shared_ptr<const Project> snapshot,
                                                      const RenderConfig& config, const std::string& format, ExportWork work) {
    if (export_busy || close_after_export) return {};
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    const auto task = std::make_shared<WaveExportTask>();
    task->path = path;
    task->sample_rate = config.sample_rate;
    task->format = juce::String(format) + ", " + juce::String(config.sample_rate / 1000.0) + " kHz";
    const auto milliseconds = TempoIndex::milliseconds(snapshot->tempos);
    const auto range = config.range.value_or(TickRange{{0}, playback_extent(*snapshot)});
    const auto seconds = static_cast<double>(milliseconds.frame(range.end).value - milliseconds.frame(range.start).value) / 1000.0;
    task->estimate = juce::String("  /  ") + (config.range ? "Range" : "Arrangement") + " ~" + juce::String(seconds, 1) + " s";
    export_job = std::jthread([guard, task, work = std::move(work)] {
        auto& outcome = task->outcome;
        try {
            work(*task, [&task](ExportProgress progress) {
                task->total.store(progress.total_frames, std::memory_order_relaxed);
                task->completed.store(progress.completed_frames, std::memory_order_relaxed);
                task->stage.store(progress.stage, std::memory_order_release);
            });
        } catch (const AudioCancelled&) {
            outcome.state = WaveExportTask::State::cancelled;
        } catch (const std::exception& e) {
            outcome.error = e.what();
            const auto* known = dynamic_cast<const Error*>(&e);
            outcome.error_code = known ? std::string(code_name(known->code)) : "internal";
            outcome.state = WaveExportTask::State::failed;
        }
        juce::MessageManager::callAsync([guard, task] {
            if (guard) guard->finish_wave_export(task);
            else publish_outcome(*task);
        });
    });
    active_export = task;
    begin_export_progress("Cancel Export");
    return task;
}

void Workspace::begin_export_progress(const char* cancel_label) {
    export_busy = true;
    export_fraction = -1;
    export_status.setVisible(true);
    export_progress.setVisible(true);
    export_cancel.setButtonText(cancel_label);
    export_cancel.setEnabled(true);
    export_cancel.setVisible(true);
    update_export_progress();
    resized();
}

void Workspace::end_export_progress() {
    export_busy = false;
    export_status.setVisible(false);
    export_progress.setVisible(false);
    export_cancel.setVisible(false);
    resized();
}

void Workspace::finish_wave_export(std::shared_ptr<WaveExportTask> task) {
    if (task->state != WaveExportTask::State::running) return;
    publish_outcome(*task);
    if (active_export != task) return;
    active_export.reset();
    end_export_progress();
    const bool failed = task->state == WaveExportTask::State::failed;
    const auto count = task->tracks ? task->tracks->plan.files.size() : task->versions ? task->versions->files.size() : 0;
    const auto frames = task->tracks ? task->tracks->frames : task->result.frames;
    report(failed ? juce::String(task->error) :
           task->state == WaveExportTask::State::cancelled ? juce::String("Export canceled") :
           "Exported " + (count ? juce::String(static_cast<int>(count)) + " files to " : juce::String()) + juce_path(task->path).getFileName() +
               (task->versions ? juce::String() : "  /  " + juce::String(static_cast<double>(frames) / task->sample_rate, 2) + " s"), failed);
}

void Workspace::cancel_wave_export() {
    if (active_export && active_export->control.cancel()) {
        export_status.setText("Canceling export...", juce::dontSendNotification);
        export_cancel.setEnabled(false);
    }
    if (active_render) {
        active_render->stop.request_stop();
        export_status.setText("Canceling render...", juce::dontSendNotification);
        export_cancel.setEnabled(false);
    }
    if (active_compare) {
        active_compare->stop.request_stop();
        export_cancel.setEnabled(false);
    }
}

void Workspace::update_export_progress() {
    if (active_render && export_cancel.isEnabled()) {
        // Another project took the place of the one that is being rendered.
        if (active_render->generation != state.generation) { cancel_wave_export(); return; }
        const auto total = active_render->total.load(std::memory_order_relaxed);
        const auto completed = active_render->completed.load(std::memory_order_relaxed);
        export_fraction = total ? std::min(1.0, static_cast<double>(completed) / static_cast<double>(total)) : -1.0;
        export_status.setText("Rendering to audio  /  " + juce::String::fromUTF8(active_render->placement.name.c_str()),
                              juce::dontSendNotification);
    }
    if (active_compare && export_cancel.isEnabled()) {
        if (active_compare->generation != state.generation) { cancel_wave_export(); return; }
        const auto total = active_compare->total.load(std::memory_order_relaxed);
        export_fraction = total ? std::min(1.0, static_cast<double>(active_compare->completed.load(std::memory_order_relaxed)) / static_cast<double>(total)) : -1.0;
        export_status.setText("Rendering both to compare  /  " + juce::String::fromUTF8(active_compare->mixes[0].name.c_str()) + " and " +
                              juce::String::fromUTF8(active_compare->mixes[1].name.c_str()), juce::dontSendNotification);
    }
    if (!active_export || !export_cancel.isEnabled()) return;
    const auto& task = *active_export;
    const auto stage = task.stage.load(std::memory_order_acquire);
    const auto total = task.total.load(std::memory_order_relaxed);
    const auto completed = task.completed.load(std::memory_order_relaxed);
    auto label = task.format;
    if (stage == ExportStage::preparing) label = "Preparing snapshot  /  " + label + task.estimate;
    else if (stage == ExportStage::rendering) {
        label = "Rendering snapshot  /  " + label;
        if (total) label += "  /  " + juce::String(static_cast<double>(completed) / task.sample_rate, 1) +
            " of " + juce::String(static_cast<double>(total) / task.sample_rate, 1) + " s";
    } else label = "Validating and publishing  /  " + label;
    export_fraction = stage == ExportStage::rendering && total ?
        std::min(1.0, static_cast<double>(completed) / static_cast<double>(total)) : -1.0;
    export_status.setText(label, juce::dontSendNotification);
}

void Workspace::show_properties(juce::Point<int> anchor) {
    close_properties();
    arrangement.cancel();
    roll.cancel();
    inspector.refresh(true);
    inspector.setSize(236, inspector.getHeight());
    properties_popup = std::make_unique<juce::CallOutBox>(inspector,
        juce::Rectangle<int>(anchor.x, anchor.y, 1, 1), this);
    properties_popup->setTitle("Inspector");
    properties_popup->enterModalState(isShowing());
}

namespace {
// Render, Settings and similar windows float over the main window without their own taskbar or Alt+Tab entry.
class DeviceWindow final : public FloatingWindow {
public:
    DeviceWindow(juce::String title, std::function<void()> close, bool resizable = true)
        : FloatingWindow(std::move(title), juce::Colours::lightgrey, closeButton), close(std::move(close)) {
        setUsingNativeTitleBar(true);
        setResizable(resizable, resizable);
        if (resizable) setResizeLimits(400, 180, 8192, 8192);
        place_on_desktop();
    }
    bool escape_closes{};
    bool keyPressed(const juce::KeyPress& key) override {
        if (!escape_closes || key != juce::KeyPress::escapeKey) return FloatingWindow::keyPressed(key);
        closeButtonPressed();
        return true;
    }
    void closeButtonPressed() override {
        // A window that closes while it has the focus gives it to KJ. Otherwise Windows can choose another program.
        if (isActiveWindow()) activate_main_window();
        auto callback = close;
        juce::MessageManager::callAsync(std::move(callback));
    }

private:
    std::function<void()> close;
};
}

void Workspace::set_device_editor(std::function<bool(const InstrumentProvider*)> available, EditorFactory factory) {
    editor_available = available;
    instrument_editor.has_original = std::move(available);
    editor_factory = std::move(factory);
    instrument_editor.open_original = [this](TrackId track) { show_device_editor(track); };
}

void Workspace::set_plugin_host(PluginHost host) {
    plugin_host = std::move(host);
    state.offers = plugin_host.offers;
    if (state.offers.prepare) state.offers.prepare = [this, prepare = state.offers.prepare](const std::string& type) {
        if (autosaver) autosaver->protect(state); // The first use of a plug-in can take KJ down.
        prepare(type);
    };
}

void Workspace::refresh_devices(std::string_view new_type) {
    // A catalog admission can restore a track or insert without changing the saved project.
    const auto uses = [new_type](const std::vector<Insert>& chain) {
        return std::ranges::any_of(chain, [new_type](const Insert& slot) { return slot.type == new_type; });
    };
    const auto& project = *state.view.project;
    if (std::ranges::any_of(project.tracks, [&](const Track& track) {
            return track.instrument.type == new_type || uses(track.inserts);
        }) || std::ranges::any_of(project.groups, [&](const Group& group) { return uses(group.inserts); }) ||
        uses(project.master_inserts))
        transport.invalidate_schedule();
    refresh();
}

const Insert* Workspace::find_insert(std::uint64_t channel, SlotId slot) const {
    const auto* chain = find_chain(*state.view.project, channel);
    if (!chain) return nullptr;
    const auto found = std::ranges::find(*chain, slot, &Insert::id);
    return found == chain->end() ? nullptr : &*found;
}

// Panels stay between the menu and the transport, so both can always be reached.
juce::Rectangle<int> Workspace::panel_room() const {
    return getLocalBounds().withTrimmedTop(menu_size + header_size)
        .withTrimmedBottom(transport_size + footer_size + (export_busy ? export_row_size : 0) + (comparison ? CompareBar::height : 0)).reduced(8);
}

void Workspace::show_fx(std::uint64_t channel) {
    if (fx_generation != state.generation) close_fx_editor();
    fx_generation = state.generation;
    fx_chain.show(channel);
    chain_panel.set_title(fx_chain.title());
    if (!std::exchange(chain_placed, true)) chain_panel.place(panel_room().getTopRight());
    chain_panel.fit();
    chain_panel.setVisible(true);
    chain_panel.toFront(false);
    if (isShowing()) fx_chain.grabKeyboardFocus();
}

void Workspace::close_chain() {
    fx_chain.cancel_drag();
    chain_panel.setVisible(false);
}

void Workspace::title_effect_panel() {
    const auto* slot = find_insert(fx_owner, fx_slot);
    const auto* provider = slot ? state.devices.processor_effect(slot->type) : nullptr;
    if (provider) effect_panel.set_title(juce::String(std::string(provider->name)) + "  /  " + channel_label(*state.view.project, fx_owner));
}

void Workspace::refresh_fx() {
    // A replaced project reuses entity IDs, so its windows never carry over.
    if (fx_generation != state.generation) {
        close_fx_editor();
        close_chain();
        return;
    }
    if (chain_panel.isVisible()) {
        if (fx_chain.refresh()) chain_panel.set_title(fx_chain.title());
        else close_chain();
    }
    if (!fx_session.phase || applying_fx) return;
    show_fx_sources();
    title_effect_panel();
    const auto* slot = find_insert(fx_owner, fx_slot);
    if (!slot || slot->state.type != fx_base.type || slot->state.schema != fx_base.schema ||
        !state.devices.processor_effect(slot->type)) {
        close_fx_editor();
    } else if (slot->state != fx_base) {
        if (fx_session.phase() == EditorPhase::opening) {
            close_fx_editor();
            return;
        }
        try {
            fx_session.restore(state.devices.effective_effect(slot->state));
            fx_base = slot->state;
        } catch (const std::exception& e) {
            close_fx_editor();
            report(error_text(e));
        }
    }
}

void Workspace::show_fx_sources() {
    const auto* slot = find_insert(fx_owner, fx_slot);
    if (!slot || !fx_controls) return;
    const auto& project = *state.view.project;
    std::vector<KeyPanel::Source> sources;
    for (const auto id : key_sources(project, fx_owner)) {
        const auto add = [&](const auto& channels) {
            for (const auto& item : channels)
                if (item.id.value == id) sources.push_back({id, juce::String::fromUTF8(item.name.c_str())});
        };
        add(project.tracks);
        add(project.groups);
    }
    fx_controls->show_key(std::move(sources), slot->key);
    std::vector<NotesPanel::Source> players;
    bool on_track = false;
    for (const auto& track : project.tracks) {
        if (track.id.value == fx_owner) on_track = true;
        else players.push_back({track.id, juce::String::fromUTF8(track.name.c_str())});
    }
    fx_controls->show_notes(on_track ? "This track" : "Off", std::move(players), slot->notes.value == fx_owner ? TrackId{} : slot->notes);
    fx_controls->show_audio(project, slot->state);
}

void Workspace::show_fx_readings() {
    if (!fx_controls) return;
    std::array<float, 4096> left, right;
    std::size_t other = 0; // The place of the watched channel, after the signals of the effect.
    for (const auto& lane : transport.effect_lanes()) {
        if (lane->owner != fx_owner || lane->slot != fx_slot || !lane->instance) continue;
        const auto *feed = lane->instance->readings();
        const auto *sounds = lane->instance->signals();
        if (fx_measured.lock() != lane) {
            fx_measured = lane;
            fx_measured_entry = feed ? feed->written() : 0;
            fx_heard_frame = sounds ? sounds->written() : 0;
        }
        if (sounds) {
            const auto written = sounds->written();
            // Half of the ring stays free for the audio thread, which goes on while this reads.
            const auto first = std::max(fx_heard_frame, written - std::min<std::uint64_t>(written, sounds->depth() / 2));
            for (std::size_t signal = 0; signal < sounds->signals(); ++signal)
                for (auto frame = first; frame < written; frame += left.size()) {
                    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(left.size(), written - frame));
                    if (sounds->read(signal, frame, std::span(left).first(count), std::span(right).first(count)))
                        fx_controls->heard(signal, std::span(left).first(count), std::span(right).first(count), sounds->rate());
                }
            fx_heard_frame = written;
            other = sounds->signals();
        }
        if (!feed) break;
        const auto end = feed->written();
        std::vector<ReadingFeed::Values> entries;
        const auto first = std::max(fx_measured_entry, end - std::min<std::uint64_t>(end, ReadingFeed::depth));
        for (auto entry = first; entry < end; ++entry)
            if (const auto values = feed->read(entry)) entries.push_back(*values);
        fx_measured_entry = end;
        if (!entries.empty()) fx_controls->measured(entries);
        break;
    }
    auto& watched = transport.effect_tap().other;
    for (int pass = 0; pass < 8; ++pass) {
        const auto count = watched.read(left, right);
        if (!count) break;
        fx_controls->heard(other, std::span(left).first(count), std::span(right).first(count), transport.output_rate());
    }
}

EditorSession Workspace::descriptor_editor(
    const InstrumentProvider& provider, const DeviceState& device, std::uint64_t channel, SlotId slot, std::uint64_t window_id) {
    auto guard = juce::Component::SafePointer<Workspace>(this);
    // One undo step for what the open editor changes.
    struct Commit {
        std::uint64_t window, channel;
        SlotId slot;
        void run(Workspace& owner, const std::vector<Command>& commands) const {
            if (owner.fx_editor_id != window || commands.empty()) return;
            try {
                const juce::ScopedValueSetter flag(owner.applying_fx, true);
                owner.state.commit(commands, owner.state.view.revision);
            } catch (const std::exception& e) { owner.report(error_text(e)); }
            // Shows the committed value again when the edit was refused.
            const auto* updated = owner.find_insert(channel, slot);
            if (!updated || !owner.fx_session.restore) return;
            owner.fx_base = updated->state;
            owner.fx_session.restore(owner.state.devices.effective_effect(updated->state));
        }
    };
    const Commit commit{window_id, channel, slot};
    auto editor = std::make_unique<EffectEditor>(theme, provider,
        [guard, commit](StepBank::Changes changes) {
            std::vector<Command> commands;
            for (auto& [parameter, value] : changes)
                commands.push_back(SetInsertParameter{commit.channel, commit.slot, std::move(parameter), std::move(value)});
            if (guard) commit.run(*guard, commands);
        },
        [guard, window_id, channel, slot](InsertKey key) {
            if (!guard || guard->fx_editor_id != window_id) return;
            try {
                const Command command{SetInsertKey{channel, slot, key}};
                guard->state.commit(std::span(&command, 1), guard->state.view.revision);
            }
            catch (const std::exception& e) { guard->report(error_text(e)); }
            guard->show_fx_sources(); // The committed key again when the edit was refused.
        },
        [guard, window_id, channel, slot](TrackId source) {
            if (!guard || guard->fx_editor_id != window_id) return;
            try {
                const Command command{SetInsertNotes{channel, slot, source}};
                guard->state.commit(std::span(&command, 1), guard->state.view.revision);
            }
            catch (const std::exception& e) { guard->report(error_text(e)); }
            guard->show_fx_sources();
        },
        device_panels,
        EffectEditor::Links{.invoke = [guard, commit](std::vector<DeviceInvocation> calls) {
             std::vector<Command> commands;
             for (auto& [operation, arguments] : calls)
                 commands.push_back(InvokeInsertOperation{commit.channel, commit.slot, std::string(operation), encode_operation_arguments(arguments)});
             if (guard) commit.run(*guard, commands);
         },
         .listen = [guard, channel, slot, &provider](std::string_view id, const ParameterValue& value) {
             const auto control = std::ranges::find(provider.listening, id, &ParameterDescriptor::id);
             if (guard && control != provider.listening.end()) guard->transport.listen(channel, slot, *control, value);
         },
         .listening = [guard, channel, slot] { return guard ? guard->transport.listening(channel, slot) : std::vector<DeviceParameter>{}; },
         .channels = [guard, channel] {
             std::vector<DevicePanelHost::Channel> found;
             if (!guard) return found;
             const auto add = [&](const auto& channels) {
                 for (const auto& item : channels)
                     if (item.id.value != channel) found.push_back({item.id.value, juce::String::fromUTF8(item.name.c_str())});
             };
             add(guard->state.view.project->tracks);
             add(guard->state.view.project->groups);
             return found;
         },
         .watch = [guard](std::uint64_t watched) {
             if (!guard) return;
             guard->transport.effect_tap().channel.store(watched);
             guard->transport.effect_tap().other.clear();
         },
         .bind = [guard, commit](std::string_view binding, AudioAssetId asset) {
             if (!guard) return;
             commit.run(*guard, {BindInsertAudio{commit.channel, commit.slot, std::string(binding), asset}});
             guard->show_fx_sources();
         },
         .load = [guard, commit](std::string_view binding, std::optional<juce::File> file) {
             if (!guard || guard->fx_editor_id != commit.window) return;
             AudioTarget target{commit.channel, commit.slot, std::string(binding)};
             if (!file) { guard->choose_assets({}, {}, std::move(target)); return; }
             try { guard->import_assets({*file}, {}, guard->state.generation, guard->state.view.revision, {}, std::move(target)); }
             catch (const std::exception& e) { guard->report(error_text(e)); }
         },
         .restore = [guard](AudioAssetId asset) { if (guard) guard->choose_assets(asset); }});
    editor->show(device);
    editor->hear = [guard, channel, slot](std::string_view parameter, const ParameterValue* value) {
        if (!guard) return;
        if (value) guard->transport.deliver(channel, slot, *guard->state.view.project, parameter, *value);
        else guard->transport.cancel_parameter_preview();
    };
    editor->refresh = [guard, window_id, channel, slot] {
        const auto* current = guard && guard->fx_editor_id == window_id ? guard->find_insert(channel, slot) : nullptr;
        if (current && guard->fx_session.restore) guard->fx_session.restore(guard->state.devices.effective_effect(current->state));
    };
    fx_controls = editor.get();
    EditorSession session;
    session.restore = [view = juce::Component::SafePointer<EffectEditor>(editor.get())](const DeviceState& next) {
        if (view) view->show(next);
    };
    session.dirty = [] { return false; }; // Every control commits at once.
    session.phase = [] { return EditorPhase::open; };
    session.front = [this] { effect_panel.toFront(true); };
    session.end = [this] {
        effect_panel.setVisible(false);
        effect_panel.clear();
    };
    effect_panel.show(std::move(editor));
    if (!std::exchange(effect_placed, true)) {
        // Beside the chain when there is room for both.
        const auto room = panel_room();
        const auto left = chain_panel.isVisible() ? chain_panel.getX() - effect_panel.getWidth() - 8 : room.getCentreX() - effect_panel.getWidth() / 2;
        effect_panel.place({std::max(room.getX(), left), room.getY()});
    }
    effect_panel.setVisible(true);
    effect_panel.toFront(true);
    return session;
}

void Workspace::show_fx_editor(std::uint64_t channel, SlotId slot_id) {
    if (fx_session.phase && fx_owner == channel && fx_slot == slot_id && fx_session.phase() != EditorPhase::failed) {
        if (fx_session.phase() == EditorPhase::unresponsive) request_editor_close(true, true);
        else fx_session.front();
        return;
    }
    if (fx_session.checkpoint) {
        try { fx_session.checkpoint(); }
        catch (const std::exception& e) { report("Effect edits are pending: " + error_text(e)); return; }
    }
    close_fx_editor();
    const auto* slot = find_insert(channel, slot_id);
    if (!slot || slot->state.type.empty()) return;
    try {
        const auto device = state.devices.effective_effect(slot->state);
        const auto* provider = state.devices.processor_effect(slot->type);
        const bool original = editor_factory && editor_available && editor_available(provider);
        if (!original && provider->sparse_parameters) return;
        auto guard = juce::Component::SafePointer<Workspace>(this);
        const auto window_id = ++fx_editor_id;
        auto content = !original ? descriptor_editor(*provider, device, channel, slot_id, window_id) : editor_factory(device, [guard, window_id, channel, slot_id](DeviceState next, std::optional<DeviceParameter>) {
            if (!guard || guard->fx_editor_id != window_id)
                throw Error(ErrorCode::conflict, "This effect editor has expired. Close and reopen it to continue editing.");
            const auto* current = guard->find_insert(channel, slot_id);
            if (!current || current->state != guard->fx_base || guard->fx_generation != guard->state.generation)
                throw Error(ErrorCode::conflict, "The effect editor belongs to an older slot revision. Close and reopen it to continue editing.");
            const juce::ScopedValueSetter flag(guard->applying_fx, true);
            const Command command{CheckpointInsertState{channel, slot_id, std::move(next)}};
            guard->state.commit(std::span(&command, 1), guard->state.view.revision);
            if (const auto* updated = guard->find_insert(channel, slot_id)) guard->fx_base = updated->state;
        }, {}, [this](juce::String error) { report(error); });
        fx_owner = channel;
        fx_slot = slot_id;
        fx_generation = state.generation;
        fx_base = slot->state;
        fx_session = std::move(content);
        show_fx_sources();
        title_effect_panel();
        transport.effect_tap().clear();
        transport.effect_tap().slot.store(slot_id.value);
    } catch (const std::exception& error) { report(error_text(error)); }
}

void Workspace::close_fx_editor() {
    if (fx_controls) {
        fx_controls->abandon_drag();
        // What only the editor shows ends with it. Otherwise a track could stay on its key signal without a visible reason.
        if (const auto* slot = find_insert(fx_owner, fx_slot))
            if (const auto* provider = state.devices.processor_effect(slot->type))
                for (const auto& control : provider->listening) transport.listen(fx_owner, fx_slot, control, control.initial);
    }
    ++fx_editor_id;
    transport.effect_tap().slot.store(0);
    transport.effect_tap().channel.store(0);
    transport.effect_tap().clear();
    transport.effect_tap().other.clear();
    if (fx_session.end) fx_session.end();
    fx_session = {};
}

void Workspace::show_device_editor(TrackId target) {
    if (editor_session.phase && target == edited_track && editor_session.phase() != EditorPhase::failed) {
        if (editor_session.phase() == EditorPhase::unresponsive) request_editor_close(false, true);
        else editor_session.front();
        return;
    }
    if (!synchronize_editor(editor_session, false)) return;
    close_device_editor();
    try {
        const auto track = std::ranges::find(state.view.project->tracks, target, &Track::id);
        if (track == state.view.project->tracks.end()) return;
        const auto device = state.devices.effective(track->instrument);
        auto guard = juce::Component::SafePointer<Workspace>(this);
        const auto window_id = ++editor_window_id;
        auto content = editor_factory(device, [guard, window_id](DeviceState next, std::optional<DeviceParameter> edit) {
            if (!guard || guard->editor_window_id != window_id)
                throw Error(ErrorCode::conflict, "This instrument editor has expired. Close and reopen it to continue editing.");
            guard->apply_device_checkpoint(std::move(next), std::move(edit));
        },
            [this, target] { audition_note(60, 100, target); }, [this](juce::String error) { report(error); });
        edited_track = target;
        editor_base = track->instrument;
        editor_generation = state.generation;
        editor_session = std::move(content);
        close_instrument();
    } catch (const std::exception& error) { report(error_text(error)); }
}

void Workspace::apply_device_checkpoint(DeviceState captured, std::optional<DeviceParameter> edit) {
    const auto track = std::ranges::find(state.view.project->tracks, edited_track, &Track::id);
    if (editor_generation != state.generation || track == state.view.project->tracks.end() ||
        track->instrument != editor_base)
        throw Error(ErrorCode::conflict, "The instrument editor belongs to an older track revision. Close and reopen it to continue editing.");
    const juce::ScopedValueSetter flag(applying_device, true);
    const auto prior = state.view.project;
    const juce::ScopedValueSetter source(checkpoint_source, prior.get());
    const juce::ScopedValueSetter reuse(delivered_edit, std::move(edit));
    state.commit({CheckpointDeviceState{edited_track, std::move(captured)}});
    // A normalized no-op does not publish and therefore cannot acknowledge a preview.
    if (state.view.project == prior) transport.cancel_parameter_preview();
    const auto updated = std::ranges::find(state.view.project->tracks, edited_track, &Track::id);
    editor_base = updated->instrument;
}

bool Workspace::synchronize_editor(EditorSession& session, bool effect) {
    if (!session.checkpoint) return true;
    try {
        session.checkpoint();
        return true;
    } catch (const std::exception& error) {
        report(juce::String(effect ? "Effect edits are pending: " : "Instrument edits are pending: ") + error_text(error));
        return false;
    }
}

bool Workspace::synchronize_device(bool close) {
    if (!synchronize_editor(editor_session, false) || !synchronize_editor(fx_session, true)) return false;
    if (close) {
        close_device_editor();
        close_fx_editor();
    }
    return true;
}

// #245: the open editor when it holds changes that the project does not, or when nobody can tell.
std::optional<EditorRecord> Workspace::pending_editor(bool effect) const {
    const auto& session = effect ? fx_session : editor_session;
    if (!session.differs) return {};
    const auto phase = [&] { return session.phase ? session.phase() : EditorPhase::open; };
    bool pending = true;
    if (phase() != EditorPhase::unresponsive) {
        try { pending = session.differs(); }
        catch (const std::exception&) { pending = phase() != EditorPhase::failed; }
    }
    if (!pending) return {};
    if (effect) return EditorRecord{fx_owner, fx_slot.value, fx_base.type, phase(), true};
    return EditorRecord{edited_track.value, 0, editor_base.type, phase(), true};
}

void Workspace::service_editor(EditorSession& session, bool effect) {
    if (!session.service) return;
    if (effect) session.service([](std::string_view, ParameterValue) { return false; });
    else session.service([this](std::string_view id, ParameterValue value) {
        if (id.empty() && editor_session.phase && editor_session.phase() == EditorPhase::failed) {
            withdraw_editor_preview();
            return false;
        }
        return transport.deliver(edited_track, *state.view.project, id, value);
    });
    if (session.phase && session.phase() == EditorPhase::failed) {
        if (effect) {
            transport.effect_tap().slot.store(0);
            transport.effect_tap().clear();
        } else transport.cancel_parameter_preview();
        session.service = {};
        session.monitor = {};
    } else if (session.take_close && session.take_close()) request_editor_close(effect, false);
}

void Workspace::request_editor_close(bool effect, bool discard, std::function<void()> resume) {
    auto& session = effect ? fx_session : editor_session;
    if (!discard && synchronize_editor(session, effect)) {
        if (effect) close_fx_editor();
        else close_device_editor();
        return;
    }
    const auto id = effect ? fx_editor_id : editor_window_id;
    juce::Component::SafePointer<Workspace> guard(this);
    juce::AlertWindow::showOkCancelBox(juce::MessageBoxIconType::WarningIcon,
        effect ? "Discard effect edits?" : "Discard instrument edits?",
        "KJ could not capture this editor. Close it and discard its uncommitted edits?",
        "Discard Edits", "Keep Editor Open", this,
        juce::ModalCallbackFunction::create([guard, effect, id, resume = std::move(resume)](int answer) {
            if (!guard || answer != 1 || id != (effect ? guard->fx_editor_id : guard->editor_window_id)) return;
            if (effect) guard->close_fx_editor();
            else guard->close_device_editor();
            if (resume) resume();
        }));
}

void Workspace::withdraw_editor_preview() {
    if (!transport.parameter_preview()) return;
    if (editor_session.preview_revert && editor_generation == state.generation) {
        const auto& project = state.view.project;
        const auto track = std::ranges::find(project->tracks, edited_track, &Track::id);
        const auto inverse = editor_session.preview_revert();
        if (inverse && track != project->tracks.end() && track->instrument == editor_base &&
            transport.acknowledge_edit(project.get(), edited_track, *inverse, project, state.view.revision))
            return;
    }
    transport.cancel_parameter_preview();
}

void Workspace::close_device_editor() {
    ++editor_window_id;
    withdraw_editor_preview();
    if (editor_session.end) editor_session.end();
    editor_session = {};
}

void Workspace::close_properties() {
    if (!properties_popup) return;
    properties_popup->exitModalState(0);
    properties_popup.reset();
}

void Workspace::close_instrument() {
    instrument_editor.abandon_drag();
    close_properties();
    instrument_panel.setVisible(false);
    transport.cancel_audition(); // A note played from the panel ends with it.
    audition_track.reset();
}

void Workspace::show_instrument(TrackId track) {
    if (track.value == 0) return;
    close_properties();
    arrangement.cancel();
    roll.cancel();
    transport.cancel_audition();
    instrument_editor.show(track);
    instrument_editor.refresh_host(transport.hosting(*state.view.project));
    size_instrument();
    // Beside the track headers, so that they and the browser stay in reach.
    if (!std::exchange(instrument_placed, true)) instrument_panel.place({arrangement.getX() + header_width, panel_room().getY()});
    instrument_panel.setVisible(true);
    instrument_panel.toFront(false);
    if (isShowing()) instrument_panel.grabKeyboardFocus();
}

void Workspace::size_instrument() {
    const auto room = panel_room();
    instrument_editor.max_height = room.getHeight() - PanelFrame::title_height - PanelFrame::radius;
    instrument_editor.max_width = room.getWidth() - 2 * PanelFrame::border;
    instrument_editor.fit();
    instrument_panel.fit();
}

void Workspace::set_sample_host(SampleHost connection) {
    sounds.reset();
    sample_host = std::move(connection);
    if (sample_host.library) {
        sounds = std::make_unique<LibraryPanel>(*sample_host.library, theme, LibraryPanel::Host{
            .play = assets.preview_audio,
            .silence = [this] { transport.cancel_audition(); },
            .add = [this](const LibrarySound& sound, bool on_track) { add_library_sound(sound, on_track); },
            .tempo = [this] { return transport.clock(state.elapsed(), state.meter()).milli_bpm / 1000.0; },
            .open_folders = [this] { dispatch(sample_folders); },
            .report = arrangement.report});
        addChildComponent(*sounds);
        sounds->apply_theme();
    }
    resized();
}

void Workspace::add_library_sound(const LibrarySound& sound, bool on_track) {
    try {
        const auto base = state.view.revision;
        std::vector<Command> commands{AddLibrarySound{sound.id}};
        const AudioAssetId asset{state.preview(commands, base, 1).created_assets.front()};
        if (on_track) {
            commands.emplace_back(AddTrack{sound.name});
            const TrackId track{state.preview(commands, base, 2).created.front()};
            commands.emplace_back(RemoveInstrument{track});
            commands.emplace_back(SetTrackAudio{track, asset, transport.position()});
            state.commit(commands, base);
            select_track(track);
        } else {
            state.commit(commands, base);
            report("Added " + juce::String(sound.name) + " to the audio assets of the project", false);
        }
    } catch (const std::exception& error) { report(error_text(error)); }
}

void Workspace::audition_note(unsigned pitch, unsigned velocity, TrackId track) {
    const auto& tracks = state.view.project->tracks;
    const auto found = std::ranges::find(tracks, track, &Track::id);
    audition_track = track;
    audition_instrument = found == tracks.end() ? DeviceState{} : found->instrument;
    if (!transport.audition(pitch, velocity, audition_instrument, state.view.project.get(), track) && transport.error().isNotEmpty())
        report(transport.error());
}

bool Workspace::isInterestedInFileDrag(const juce::StringArray& files) {
    return !asset_busy && !state.opening && !files.isEmpty() && files.size() <= 16 &&
        std::ranges::all_of(files, [](const auto& file) { return audio_import::supported(file); });
}

Workspace::DropPlace Workspace::drop_place(const juce::StringArray& files, juce::Point<int> at) {
    DropPlace place;
    place.tick = transport.position();
    const auto name = files.size() == 1 ? juce::File(files[0]).getFileNameWithoutExtension() : juce::String(files.size()) + " files";
    // The part of the window under the mouse, not what a panel covers.
    const juce::Component* under = getComponentAt(at);
    while (under && under != this && under->getParentComponent() != this) under = under->getParentComponent();
    std::optional<TrackId> track;
    if (under == &instrument_panel) {
        track = instrument_editor.shown();
        place.area = instrument_panel.getBounds();
    } else if (under == &chain_panel || under == &effect_panel) {
        place.area = under->getBounds();
        place.words = "Drop it on the audio slot of an effect";
        place.possible = false;
        return place;
    } else if (under == &arrangement) {
        const auto local = at - arrangement.getPosition();
        track = arrangement.track_at(local.y);
        if (track) place.area = arrangement.track_area(*track) + arrangement.getPosition();
        if (local.x >= header_width) place.tick = Tick{arrangement.snapped(arrangement.timeline.tick(local.x - header_width))};
    }
    if (track) {
        const auto& tracks = state.view.project->tracks;
        const auto found = std::ranges::find(tracks, *track, &Track::id);
        const auto* provider = found == tracks.end() ? nullptr : state.devices.resolve(found->instrument);
        const bool takes_audio = provider && !provider->audio_bindings.empty();
        if (takes_audio && files.size() == 1) {
            place.target = AudioTarget{track->value, {}, std::string(provider->audio_bindings.front().id)};
            place.words = "Load " + name + " into " + juce::String(std::string(provider->name)) + "  /  " + juce::String::fromUTF8(found->name.c_str());
            return place;
        }
        if (takes_audio || under == &instrument_panel) {
            place.words = takes_audio ? "Drop one file on an instrument" : "This instrument does not play samples";
            place.possible = false;
            return place;
        }
    }
    place.words = (files.size() == 1 ? "New audio track: " : "New audio tracks: ") + name;
    if (!arrangement.isVisible()) {
        place.area = panel_room().withSizeKeepingCentre(320, 30);
        return place;
    }
    const auto facts = sounds ? sounds->dragged() : std::nullopt;
    place.area = arrangement.new_item_area(place.tick, facts ? facts->frames : 0, facts ? facts->rate : 0) + arrangement.getPosition();
    place.line = juce::Range<int>(arrangement.getY() + arrangement.lanes_top(), arrangement.getBottom());
    return place;
}

void Workspace::fileDragMove(const juce::StringArray& files, int x, int y) {
    if (!isInterestedInFileDrag(files)) return drop_hint.setVisible(false);
    const auto place = drop_place(files, {x, y});
    drop_hint.show(place.area, place.words, place.possible, place.line);
}

void Workspace::fileDragExit(const juce::StringArray&) { drop_hint.setVisible(false); }

void Workspace::filesDropped(const juce::StringArray& files, int x, int y) {
    drop_hint.setVisible(false);
    if (!isInterestedInFileDrag(files)) return;
    auto place = drop_place(files, {x, y});
    if (!place.possible) return report(place.words);
    juce::Array<juce::File> inputs;
    for (const auto& file : files) inputs.add(juce::File(file));
    try {
        import_assets(std::move(inputs), {}, state.generation, state.view.revision,
                      place.target ? std::nullopt : std::optional(place.tick), std::move(place.target));
    } catch (const std::exception& e) { report(error_text(e)); }
}

void Workspace::choose_assets(AudioAssetId restore, std::optional<Tick> drop, std::optional<AudioTarget> target) {
    if (chooser || asset_busy) return;
    using Browser = juce::FileBrowserComponent;
    const int file_flags = Browser::openMode | Browser::canSelectFiles |
        (restore.value || target ? 0 : Browser::canSelectMultipleItems);
    chooser = std::make_unique<juce::FileChooser>(restore.value ? "Locate the original audio file" : target ? "Load Audio" : "Import Audio",
        recent.start(RecentFiles::Kind::imports, state.path), audio_import::filter);
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    const auto generation = state.generation;
    const auto base = state.view.revision;
    chooser->launchAsync(file_flags, [guard, restore, generation, base, drop, target = std::move(target)](const auto& dialog) {
        if (!guard) return;
        auto files = dialog.getResults();
        juce::MessageManager::callAsync([guard, restore, generation, base, drop, target, files = std::move(files)]() mutable {
            if (!guard) return;
            guard->chooser.reset();
            if (files.isEmpty()) return;
            guard->recent.use_folder(RecentFiles::Kind::imports, files.getReference(0).getParentDirectory());
            try { guard->import_assets(std::move(files), restore, generation, base, drop, std::move(target)); }
            catch (const std::exception& e) { guard->report(error_text(e)); }
        });
    });
}

void Workspace::import_assets(juce::Array<juce::File> files, AudioAssetId restore, std::uint64_t generation, Revision base, std::optional<Tick> drop,
                              std::optional<AudioTarget> target) {
    if (asset_busy) return;
    if (files.isEmpty() || files.size() > 16 || (restore.value != 0 && files.size() != 1))
        throw Error(ErrorCode::limit, "Select up to 16 audio files per import or one original file to restore");
    if (asset_job.joinable()) asset_job.join();
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    const auto* original = restore.value ? find_asset(*state.view.project, restore) : nullptr;
    asset_job = std::jthread([guard, files = std::move(files), restore, generation, base, drop, target = std::move(target),
                              digest = original ? original->metadata.digest : std::string()](std::stop_token stop) {
        std::vector<Command> changes;
        juce::String failure, importing;
        int late{}; // MP3 files that do not state the silence before their sound.
        try {
            for (const auto& file : files) {
                if (stop.stop_requested()) return;
                importing = file.getFileName();
                auto [content, delay] = audio_import::read(file_path(file));
                if (delay && !delay->known) ++late;
                if (restore.value) {
                    if (delay && delay->known && content->metadata().digest != digest)
                        content = audio_import::read(file_path(file), audio_import::convert_whole).content;
                    changes.emplace_back(ReattachAudioAsset{restore, std::move(content)});
                } else {
                    auto name = file.getFileNameWithoutExtension().toStdString();
                    if (!valid_name(name)) name = "Audio Asset";
                    changes.emplace_back(AdmitAudioAsset{std::move(name), std::move(content)});
                }
            }
        } catch (const std::exception& e) {
            failure = importing + "  /  " + error_text(e);
        }
        juce::MessageManager::callAsync([guard, changes = std::move(changes), failure, late, restore, generation, base, drop, target]() mutable {
            if (!guard) return;
            guard->asset_busy = false;
            guard->assets.set_busy(false);
            if (guard->state.generation != generation || guard->state.view.revision != base) {
                guard->report("The project changed during import. Select the audio files again.");
                return;
            }
            if (failure.isNotEmpty()) { guard->report(failure); return; }
            try {
                if (restore.value) {
                    const auto content = std::get<ReattachAudioAsset>(changes.front()).content;
                    guard->state.preview(changes, base, 1);
                    if (const auto writer = guard->state.writer()) writer->restore_asset(restore, content);
                }
                if (drop) {
                    const auto count = changes.size();
                    for (std::size_t i = 0; i < count; ++i)
                        changes.emplace_back(AddTrack{std::get<AdmitAudioAsset>(changes[i]).name});
                    const auto ids = guard->state.preview(changes, base, 32);
                    for (std::size_t i = 0; i < count; ++i) {
                        changes.emplace_back(RemoveInstrument{{ids.created.at(i)}});
                        changes.emplace_back(SetTrackAudio{{ids.created.at(i)}, ids.created_assets.at(i), *drop});
                    }
                }
                if (target) {
                    const auto id = guard->state.preview(changes, base, 1).created_assets.front();
                    if (target->slot.value) changes.emplace_back(BindInsertAudio{target->channel, target->slot, target->binding, id});
                    else {
                        const auto& tracks = guard->state.view.project->tracks;
                        const auto track = std::ranges::find(tracks, TrackId{target->channel}, &Track::id);
                        const auto* provider = track == tracks.end() ? nullptr : guard->state.devices.resolve(track->instrument);
                        if (!provider) throw Error(ErrorCode::missing, "The instrument is no longer there");
                        const auto binding = std::ranges::find(provider->audio_bindings, target->binding, &AudioBindingDescriptor::id);
                        if (binding == provider->audio_bindings.end()) throw Error(ErrorCode::missing, "The instrument does not take audio");
                        for (auto& command : bind_audio(guard->state.devices, *track, *binding, id)) changes.push_back(std::move(command));
                    }
                }
                const auto edit = guard->state.commit_result(changes, base);
                if (drop) {
                    guard->show_mixer = false;
                    guard->resized();
                    guard->select_track({edit.created.front()});
                }
                if (target && !target->slot.value) {
                    guard->select_track({target->channel});
                    guard->assets.select(edit.created_assets.front());
                    return guard->report("Loaded " + juce::String::fromUTF8(std::get<AdmitAudioAsset>(changes.front()).name.c_str()) + " into the instrument", false);
                }
                guard->assets.select(restore.value ? restore : edit.created_assets.front());
                guard->report(restore.value ? "Audio asset restored" :
                    "Imported " + juce::String(static_cast<int>(edit.created_assets.size())) + " audio asset(s)" +
                        (late ? "  /  " + juce::String(late) + " MP3 without delay data may start a little late" : juce::String()), false);
            } catch (const std::exception& e) { guard->report(error_text(e)); }
        });
    });
    asset_busy = true;
    assets.set_busy(true);
    report(restore.value ? "Verifying original audio..." : "Importing audio...", false);
}

bool Workspace::version_action(const std::function<void(ProjectStorage&)>& action) {
    const auto owner = state.writer();
    if (!owner) {
        report(state.read_only() ? "Save As to keep versions of this read-only project."
                                 : "Save the project once to start keeping versions.");
        return false;
    }
    // A plug-in editor may hold the latest change.
    if (!synchronize_device(false)) return false;
    try {
        action(*owner);
        ++state.history_epoch;
    } catch (const std::exception& e) {
        report(error_text(e));
        refresh_versions();
        return false;
    }
    refresh_versions();
    return true;
}

// The working state becomes a moment first, so changing the music never loses work. The change is one undo step
// and playback goes on.
void Workspace::change_music(ProjectStorage& owner, const std::string& id, MusicOrigin to, const std::string& reason,
                             const std::string& step) {
    if (transport.recording() || pending_midi) throw Error(ErrorCode::conflict, "Stop recording before changing the music");
    state.keep_moment(Moment::change_music, reason);
    auto project = owner.open_version(id);
    state.switch_music(std::move(project), to, step);
}

void Workspace::refresh_versions() {
    VersionHistory history;
    try {
        if (const auto owner = state.writer()) history = owner->versions();
    } catch (const std::exception& e) { report(error_text(e)); }
    song_switch.show(history, !state.version_base.empty());
    place_title();
    if (versions_panel) versions_panel->show(std::move(history), state.waiting_moments());
}

void Workspace::select_variant(const std::string& name) {
    version_action([&](ProjectStorage& owner) {
        const auto history = owner.versions();
        if (state.version_base.empty() && history.current == name) return; // It is open already.
        const auto chosen = std::ranges::find(history.variants, name, &Variant::name);
        if (chosen != history.variants.end() && !chosen->head.empty())
            change_music(owner, chosen->head, {name, chosen->head, {}}, "Before switching to " + name, variant_step(name));
        else {
            state.keep_moment(Moment::change_music, "Before switching to " + name);
            state.version_base.clear();
            owner.select_variant(name);
        }
        report("Variant  /  " + juce::String::fromUTF8(name.c_str()), false);
    });
}

bool Workspace::try_variant(std::string name) {
    return version_action([&](ProjectStorage& owner) {
        const auto history = owner.versions();
        const auto taken = [&](const std::string& each) {
            return std::ranges::find(history.variants, each, &Variant::name) != history.variants.end();
        };
        if (name.empty()) {
            auto number = std::max<std::size_t>(history.variants.size(), 1) + 1;
            while (taken("Variant " + std::to_string(number))) ++number;
            name = "Variant " + std::to_string(number);
        }
        // Changes to an older version belong to the new variant alone, because the current one went on from there.
        state.keep_moment(Moment::change_music, "Before trying " + name);
        owner.create_variant(name, state.version_base);
        state.version_base.clear();
        report("New variant  /  " + juce::String::fromUTF8(name.c_str()) + "  /  The version before stays as it was", false);
    });
}

void Workspace::show_versions() {
    if (versions_window) {
        versions_window->toFront(true);
        return;
    }
    auto window = std::make_unique<PanelFrame>(theme);
    window->set_title("Versions");
    window->room = [this] { return panel_room(); };
    window->dismissed = [this] {
        // The button that asks is part of the panel.
        juce::MessageManager::callAsync([guard = juce::Component::SafePointer<Workspace>(this)] {
            if (!guard) return;
            guard->versions_panel = nullptr;
            guard->versions_window.reset();
            if (guard->isShowing()) guard->arrangement.grabKeyboardFocus();
        });
    };
    auto* panel = new VersionsPanel(theme);
    panel->save_checkpoint = [this](const std::string& name) {
        if (version_action([&](ProjectStorage&) { (void)state.name_moment(name, "desktop"); })) {
            if (versions_panel) versions_panel->clear_name();
            report("Checkpoint saved  /  " + juce::String(name), false);
        }
    };
    panel->open_version = [this](const std::string& id) {
        if (version_action([&](ProjectStorage& owner) {
            auto chosen = id;
            if (const auto place = VersionsPanel::waiting_place(id)) chosen = state.store_waiting().at(*place);
            change_music(owner, chosen, {owner.versions().current, {}, chosen}, "Before going back", "Open Version");
        }))
            report("Version opened  /  Save to keep it as the project file", false);
    };
    panel->select_variant = [this](const std::string& name) { select_variant(name); };
    panel->new_variant = [this](const std::string& name, const std::string&) {
        if (try_variant(name) && versions_panel) versions_panel->clear_name();
    };
    panel->rename_variant = [this](const std::string& name, const std::string& to) {
        if (version_action([&](ProjectStorage&) { state.rename_variant(name, to); }) && versions_panel)
            versions_panel->clear_name();
    };
    panel->remove_variant = [this](const std::string& name) {
        version_action([&](ProjectStorage& owner) { owner.remove_variant(name); });
    };
    versions_panel = panel;
    window->show(std::unique_ptr<juce::Component>(panel));
    versions_window = std::move(window);
    addAndMakeVisible(*versions_window);
    versions_window->place(panel_room().getCentre() - versions_window->getLocalBounds().getCentre());
    refresh_versions();
    versions_window->toFront(isShowing());
}

void Workspace::show_relations() {
    if (!relations_window) {
        juce::Component::SafePointer<Workspace> guard(this);
        auto window = std::make_unique<DeviceWindow>("Roles and Relations", [guard] {
            if (!guard) return;
            guard->relations_panel = nullptr;
            guard->relations_window.reset();
        });
        window->escape_closes = true;
        window->setBackgroundColour(theme.colors.panel);
        window->setLookAndFeel(&theme);
        auto* panel = new RelationsPanel(state, theme);
        panel->apply = [this](Command command, Revision base) {
            try { state.commit(std::array{std::move(command)}, base); }
            catch (const std::exception& error) { report(error_text(error)); }
        };
        relations_panel = panel;
        window->setContentOwned(panel, true);
        window->setResizeLimits(520, 400, 4096, 4096);
        window->centreAroundComponent(this, window->getWidth(), window->getHeight());
        relations_window = std::move(window);
    }
    relations_window->setVisible(true);
    relations_window->toFront(true);
}

void Workspace::show_phase() {
    if (!phase_window) {
        juce::Component::SafePointer<Workspace> guard(this);
        auto window = std::make_unique<DeviceWindow>("Phase", [guard] {
            if (!guard) return;
            guard->phase_panel = nullptr;
            guard->phase_window.reset();
        });
        window->escape_closes = true;
        window->setBackgroundColour(theme.colors.panel);
        window->setLookAndFeel(&theme);
        auto* panel = new PhasePanel(state, theme);
        panel->start = [this](std::shared_ptr<const Project> project, PhaseRequest request, std::string startedBy) {
            return live.start_phase(std::move(project), std::move(request), std::move(startedBy), false);
        };
        panel->status = [this](const std::string& id) { return live.phase_status(id); };
        panel->cancel = [this](const std::string& id) { live.cancel_phase(id); };
        panel->apply = [this](std::span<const Command> commands, Revision base) {
            try { state.commit(commands, base); }
            catch (const std::exception& error) { report(error_text(error)); }
        };
        panel->report = [this](const juce::String& text) { report(text, false); };
        panel->audition = [this](std::shared_ptr<const Project> project, TickRange range) {
            return transport.audition_project(std::move(project), range);
        };
        phase_panel = panel;
        window->setContentOwned(panel, true);
        window->setResizeLimits(760, 520, 4096, 4096);
        window->centreAroundComponent(this, window->getWidth(), window->getHeight());
        phase_window = std::move(window);
    }
    phase_window->setVisible(true);
    phase_window->toFront(true);
}

void Workspace::show_send_changes(const Mixer::SoundPlace& place) {
    if (!send_window) {
        juce::Component::SafePointer<Workspace> guard(this);
        auto window = std::make_unique<DeviceWindow>("Send Changes", [guard] {
            if (!guard) return;
            guard->send_panel = nullptr;
            guard->send_window.reset();
        });
        window->escape_closes = true;
        window->setBackgroundColour(theme.colors.panel);
        window->setLookAndFeel(&theme);
        auto* panel = new SendChangesPanel(state, theme);
        panel->report = [this](const juce::String& what, bool problem) { report(what, problem); };
        send_panel = panel;
        window->setContentOwned(panel, true);
        window->setResizeLimits(480, 320, 4096, 4096);
        window->centreAroundComponent(this, window->getWidth(), window->getHeight());
        send_window = std::move(window);
    }
    send_panel->show(place);
    send_window->setVisible(true);
    send_window->toFront(true);
}

void Workspace::show_render() {
    if (render_view) {
        render_view->toFront(true);
        return;
    }
    juce::Component::SafePointer<Workspace> guard(this);
    auto window = std::make_unique<DeviceWindow>("Render", [guard] {
        if (!guard) return;
        guard->render_panel = nullptr;
        guard->render_view.reset();
    }, false);
    window->escape_closes = true;
    window->setBackgroundColour(theme.colors.panel);
    auto* panel = new RenderPanel(theme, render_settings);
    panel->settings_changed = [this] { if (render_panel) render_settings = render_panel->settings; };
    panel->cancel = [this] { cancel_wave_export(); };
    panel->show_file = [](const std::filesystem::path& path) { juce_path(path).revealToUser(); };
    panel->choose_folder = [this] {
        if (chooser || !render_panel) return;
        file_dialog(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                    "Choose the destination folder", {}, render_panel->destination_folder(),
                    [this](const juce::File& folder) { if (render_panel) render_panel->set_folder(folder); });
    };
    panel->render = [this] {
        try { start_render(); }
        catch (const std::exception& error) { if (render_panel) render_panel->refuse(error_text(error)); }
    };
    render_panel = panel;
    window->setContentOwned(panel, true);
    // The window lives outside the workspace, so it does not inherit the theme.
    window->setLookAndFeel(&theme);
    window->centreAroundComponent(this, window->getWidth(), window->getHeight());
    render_view = std::move(window);
    refresh_render();
    render_view->setVisible(true);
    render_view->toFront(true);
}

void Workspace::refresh_render() {
    if (!render_panel) return;
    render_panel->show(state.view.project, juce::String(state.display_name()), arrangement.time_selection,
                       recent.start(RecentFiles::Kind::exports, state.path));
    render_panel->tick(export_busy);
}

void Workspace::start_render() {
    // An open plug-in editor may still hold changes that belong in the render.
    if (!render_panel || export_busy || !synchronize_device(false)) return;
    refresh_render();
    const auto& chosen = render_panel->settings;
    const auto range = render_panel->ticks();
    const auto folder = file_path(render_panel->destination_folder());
    if (chosen.source == RenderSettings::Source::tracks) {
        const auto path = available_folder(folder, output_file_name(render_panel->file_name().toStdString(), ""));
        recent.use_folder(RecentFiles::Kind::exports, juce_path(folder));
        if (const auto task = run_track_export(AtomicFolder::target(path), state.view.project,
                                               {chosen.sample_rate, range, true, &transport.domain()}, render_panel->track_options()))
            render_panel->follow(task);
        return;
    }
    if (chosen.source == RenderSettings::Source::versions) {
        const auto path = available_folder(folder, output_file_name(render_panel->file_name().toStdString(), ""));
        recent.use_folder(RecentFiles::Kind::exports, juce_path(folder));
        if (const auto task = run_version_export(AtomicFolder::target(path), state.view.project,
                                                 {chosen.sample_rate, range, true, &transport.domain()}, render_panel->version_choice(), chosen.options))
            render_panel->follow(task);
        return;
    }
    const auto file_name = output_file_name(render_panel->file_name().toStdString(), audio_file_extension(chosen.options.format));
    const auto path = chosen.existing == RenderSettings::Existing::number ? available_output(folder, file_name)
        : folder / std::filesystem::path(std::u8string(file_name.begin(), file_name.end()));
    const auto destination = select_wave_destination(path, state.path);
    recent.use_folder(RecentFiles::Kind::exports, juce_path(folder));
    const auto begin = [this, destination, config = RenderConfig{chosen.sample_rate, range, true, &transport.domain()},
                        options = chosen.options, project = state.view.project](bool replace) {
        if (const auto task = run_wave_export(destination, project, config, replace, options); task && render_panel)
            render_panel->follow(task);
    };
    if (destination.exists() && chosen.existing == RenderSettings::Existing::ask)
        confirm_replace(destination, [begin] { begin(true); });
    else begin(destination.exists());
}

void Workspace::show_audio_render(std::uint64_t channel, bool items) {
    if (!audio_render_view) {
        juce::Component::SafePointer<Workspace> guard(this);
        auto window = std::make_unique<DeviceWindow>("Render to Audio", [guard] {
            if (!guard) return;
            guard->audio_render_panel = nullptr;
            guard->audio_render_view.reset();
        }, false);
        window->escape_closes = true;
        window->setBackgroundColour(theme.colors.panel);
        auto* panel = new AudioRenderPanel(theme, audio_render_settings);
        panel->settings_changed = [this] { if (audio_render_panel) audio_render_settings = audio_render_panel->settings; };
        panel->cancel = [this] { if (active_render) cancel_wave_export(); };
        panel->render = [this] {
            try { start_audio_render(); }
            catch (const std::exception& error) { if (audio_render_panel) audio_render_panel->refuse(error_text(error)); }
        };
        audio_render_panel = panel;
        window->setContentOwned(panel, true);
        // The window lives outside the workspace, so it does not inherit the theme.
        window->setLookAndFeel(&theme);
        window->centreAroundComponent(this, window->getWidth(), window->getHeight());
        audio_render_view = std::move(window);
    }
    refresh_audio_render();
    audio_render_panel->choose_source(channel, items);
    if (!external_midi_warnings(*state.view.project).empty())
        report("External MIDI is not rendered. Record the synth to audio and mute its MIDI track.", false);
    audio_render_view->setVisible(true);
    audio_render_view->toFront(true);
}

void Workspace::refresh_audio_render() {
    if (!audio_render_panel) return;
    std::set<std::uint64_t> items;
    for (const auto clip : state.selection.clips) items.insert(clip.value);
    for (const auto region : state.selection.regions) items.insert(region.value);
    audio_render_panel->show(state.view.project, arrangement.time_selection, std::move(items));
    audio_render_panel->tick(export_busy);
}

void Workspace::start_audio_render() {
    // An open plug-in editor may still hold changes that belong in the render.
    if (!audio_render_panel || export_busy || !synchronize_device(false)) return;
    refresh_audio_render();
    if (const auto task = run_audio_render(state.view.project, audio_render_panel->request(), audio_render_panel->placement(), false))
        audio_render_panel->follow(task);
}

std::shared_ptr<AudioRenderTask> Workspace::run_audio_render(std::shared_ptr<const Project> project, ChannelRenderRequest request,
                                                             RenderPlacement placement, bool requested_by_client) {
    if (export_busy || close_after_export) return {};
    request.domain = &transport.domain();
    if (placement.keep) project = std::make_shared<const Project>(song_to_keep(*project, *placement.keep, state.devices));
    (void) channel_render_range(*project, request);
    const auto task = std::make_shared<AudioRenderTask>();
    task->placement = checked_placement(*project, std::move(placement));
    task->request = std::move(request);
    task->source = std::move(project);
    task->generation = state.generation;
    task->requested_by_client = requested_by_client;
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    export_job = std::jthread([guard, task, devices = state.devices] {
        task->run(devices);
        juce::MessageManager::callAsync([guard, task] { if (guard) guard->finish_audio_render(task); });
    });
    active_render = task;
    begin_export_progress("Cancel Render");
    return task;
}

void Workspace::finish_audio_render(std::shared_ptr<AudioRenderTask> task) {
    if (active_render != task) return;
    active_render.reset();
    end_export_progress();
    task->finish(*state.view.project, state.generation, [this](std::span<const Command> commands) {
        return state.commit_result(commands, state.view.revision);
    });
    if (task->state == AudioRenderTask::State::failed) report(juce::String::fromUTF8(task->error.c_str()));
    else if (task->state == AudioRenderTask::State::cancelled) report("Render canceled", false);
    else if (task->placement.keep && !task->requested_by_client)
        report("Audio kept  /  " + mixer.sound_name(*task->placement.keep) + "  /  " + juce::File::descriptionOfSizeInBytes(static_cast<juce::int64>(task->media.bytes)), false);
    else {
        if (!task->requested_by_client) {
            if (task->track) {
                state.selection.choose_region({task->track}, {task->region}, false);
                state.publish();
            }
            assets.select(task->asset);
        }
        report("Rendered " + juce::String::fromUTF8(task->placement.name.c_str()) + "  /  " +
               juce::String(static_cast<double>(task->media.frames) / task->media.rate, 2) + " s", false);
    }
    refresh_audio_render();
}

void Workspace::remember_audio_device() {
    // Nothing is stored while KJ follows the default device. The transport opens this state again on demand.
    transport.remember_device();
    if (!preferences) return;
    if (transport.device_state) preferences->setValue("audioDevice", transport.device_state.get());
    else preferences->removeValue("audioDevice");
    preferences->saveIfNeeded();
}

void Workspace::set_dark(bool value) {
    if (dark == value) return;
    dark = value;
    if (preferences) preferences->setValue("darkTheme", dark);
    change_theme();
}

void Workspace::set_preview_automation(bool value) {
    transport.follow_automation(value);
    if (preferences) preferences->setValue("previewAutomation", value);
}

void Workspace::set_multicore_playback(bool value) {
    transport.set_multicore_enabled(value);
    if (preferences) {
        preferences->setValue("multicorePlayback", value);
        preferences->saveIfNeeded();
    }
}

// The panels of the first start.
void Workspace::reset_layout() {
    rack.cancel();
    show_mixer = dock_mixer = show_patterns = show_assets = show_library = show_instruments = show_rack = false;
    show_piano = true;
    browser_width = default_browser_width;
    lower_height = default_editor_height;
    dock_height = default_dock_height;
    rack_height = default_rack_height;
    rack_positioned = false;
    layout_choice.setSelectedId(0, juce::dontSendNotification);
    if (preferences) preferences->setValue("workspaceLayout", 0);
    resized();
}

void Workspace::set_autosave(std::filesystem::path folder) {
    if (folder.empty()) return;
    autosaver = std::make_unique<Autosaver>(std::move(folder));
    autosaver->set_interval(std::chrono::minutes(autosave_minutes));
    find_unsaved_work(false);
}

void Workspace::set_autosave_minutes(int minutes) {
    autosave_minutes = minutes;
    if (autosaver) autosaver->set_interval(std::chrono::minutes(minutes));
    if (preferences) preferences->setValue("autosaveMinutes", minutes);
}

juce::File Workspace::projects_folder() const {
    const auto chosen = preferences ? preferences->getValue("projectsFolder") : juce::String();
    if (juce::File::isAbsolutePath(chosen)) return juce::File(chosen);
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("KJ Projects");
}

void Workspace::set_projects_folder(const juce::File& folder) {
    if (!preferences) return;
    if (folder == juce::File{}) preferences->removeValue("projectsFolder");
    else preferences->setValue("projectsFolder", folder.getFullPathName());
}

bool Workspace::opens_last() const { return preferences && stored_flag(*preferences, "openLastProject", false); }

void Workspace::set_opens_last(bool value) {
    if (preferences) preferences->setValue("openLastProject", value);
}

void Workspace::tick_autosave() {
    if (!autosaver) return;
    autosaver->tick(state);
    if (const auto problem = autosaver->take_error()) {
        try { std::rethrow_exception(problem); }
        catch (const std::exception& e) { report("Autosave failed. Save your project to protect it  /  " + error_text(e)); }
    }
    if (recovery_scan.valid() && recovery_scan.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            auto copies = recovery_scan.get();
            if (recovery_asked || recovery_panel || !copies.empty()) recovery_found = std::move(copies);
        } catch (const std::exception& e) { report(error_text(e)); }
        recovery_asked = false;
    }
    if (recovery_found && isShowing() && !state.opening && !chooser && !juce::Component::getCurrentlyModalComponent())
        show_unsaved_work(*std::exchange(recovery_found, std::nullopt));
}

// The question asked from the menu is answered also when there is nothing to recover.
void Workspace::find_unsaved_work(bool asked) {
    if (!autosaver) return;
    recovery_asked |= asked;
    if (recovery_scan.valid()) return;
    recovery_scan = std::async(std::launch::async, [folder = autosaver->folder()] {
        prune_autosaves(folder);
        return list_autosaves(folder);
    });
}

void Workspace::show_unsaved_work(std::vector<AutosaveInfo> copies) {
    if (recovery_window) {
        recovery_panel->show(std::move(copies));
        recovery_window->toFront(true);
        return;
    }
    juce::Component::SafePointer<Workspace> guard(this);
    const auto dismiss = [guard] {
        if (!guard) return;
        guard->recovery_panel = nullptr;
        guard->recovery_window.reset();
    };
    auto window = std::make_unique<DeviceWindow>("Recover Unsaved Work", dismiss);
    window->escape_closes = true;
    window->setBackgroundColour(theme.colors.panel);
    window->setResizeLimits(560, 240, 1600, 1000);
    auto* panel = new RecoveryPanel(theme);
    panel->close = [frame = window.get()] { frame->closeButtonPressed(); };
    panel->open_copy = [guard, dismiss](const AutosaveInfo& copy) {
        // The window would cover the question about the open project.
        juce::MessageManager::callAsync([guard, dismiss, copy] {
            dismiss();
            if (guard) guard->open_unsaved_work(copy);
        });
    };
    panel->save_copy = [this](const AutosaveInfo& copy) { save_unsaved_work(copy); };
    panel->delete_copy = [this](const AutosaveInfo& copy) { delete_unsaved_work(copy); };
    recovery_panel = panel;
    window->setContentOwned(panel, true);
    window->setLookAndFeel(&theme);
    window->centreAroundComponent(this, window->getWidth(), window->getHeight());
    recovery_window = std::move(window);
    recovery_window->setVisible(true);
    recovery_window->toFront(true);
    panel->show(std::move(copies));
}

void Workspace::save_unsaved_work(const AutosaveInfo& copy) {
    file_dialog(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        "Save recovered work as a new project", "*.kj", recent.start(RecentFiles::Kind::projects, copy.source.project),
        [this, copy](const juce::File& chosen) {
            const auto file = output_file(chosen, "kj");
            copy_autosave(autosaver->folder(), copy.id, file_path(file));
            AutosaveSession::open(autosaver->folder(), copy.id).discard();
            recent.add(file);
            report("Recovered work saved  /  " + file.getFileName(), false);
            find_unsaved_work(false);
        });
}

void Workspace::delete_unsaved_work(const AutosaveInfo& copy) {
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    juce::AlertWindow::showAsync(juce::MessageBoxOptions()
        .withIconType(juce::MessageBoxIconType::WarningIcon)
        .withTitle("Delete this unsaved work?")
        .withMessage("The recovery copy of " + RecoveryPanel::label(copy) + " from " + RecoveryPanel::when(copy) +
                     " will be deleted. " + (copy.source.project.empty() ? "It was never saved to a file." : "The project file stays as it is."))
        .withButton("Delete").withButton("Cancel").withAssociatedComponent(recovery_panel),
        [guard, copy](int button) {
            if (!guard || button != 1) return;
            try { AutosaveSession::open(guard->autosaver->folder(), copy.id).discard(); }
            catch (const std::exception& e) { guard->report(error_text(e)); }
            guard->find_unsaved_work(false);
        });
}

void Workspace::show_settings(const juce::String& section) {
    if (settings_window) {
        settings_panel->show(section);
        settings_window->toFront(true);
        return;
    }
    juce::Component::SafePointer<Workspace> guard(this);
    auto window = std::make_unique<DeviceWindow>("Settings", [guard] {
        if (!guard) return;
        guard->settings_panel = nullptr;
        guard->settings_window.reset();
    });
    window->setResizeLimits(SettingsPanel::least_width, SettingsPanel::least_height, 1200, 1000);
    window->escape_closes = true;
    window->setBackgroundColour(theme.colors.panel);
    // While a project opens, the workspace waits and its settings with it.
    const auto idle = [this](auto change) {
        return [this, change](auto value) { if (!state.opening) change(value); };
    };
    std::vector<std::unique_ptr<SettingsSection>> pages;
    pages.push_back(std::make_unique<AudioSettings>(theme, transport, [this] { remember_audio_device(); }, [this] { store_input_timing(); },
        [this] { return transport.multicore_enabled(); }, [this](bool value) { set_multicore_playback(value); }));
    if (plugin_host.folders.list) {
        auto page = std::make_unique<FolderSettings>(theme, "Plug-ins", "vst vst3 report", plugin_host.folders, plugin_folder_words);
        page->folders.rescan = [this] { rescan_project_plugins(); };
        page->folders.extra = plugin_host.show_report;
        pages.push_back(std::move(page));
    }
    if (sample_host.folders.list) {
        auto page = std::make_unique<FolderSettings>(theme, "Samples", "sample sound library loop one shot open", sample_host.folders, sample_folder_words);
        page->folders.rescan = sample_host.rescan;
        page->folders.extra = sample_host.open_own;
        pages.push_back(std::move(page));
    }
    pages.push_back(std::make_unique<MidiSettings>(theme, transport.midi));
    pages.push_back(std::make_unique<AppearanceSettings>(theme, AppearanceSettings::Link{
        [this] { return dark; }, [this] { return layout_choice.getSelectedId(); },
        [this](bool value) { set_dark(value); },
        idle([this](int preset) {
            apply_layout(preset);
            if (settings_window) settings_window->toFront(true); // The layout moved the focus to the workspace.
        }),
        [this] {
            set_dark(true);
            if (!state.opening) reset_layout();
        }}));
    pages.push_back(std::make_unique<EditingSettings>(theme, EditingSettings::Link{
        [this] { return snap.getSelectedId(); }, [this] { return roll.typing_keyboard; },
        [this] { return transport.auditions_follow_automation(); },
        idle([this](int id) { snap.setSelectedId(id, juce::sendNotificationSync); }),
        idle([this](bool value) { roll.set_typing_keyboard(value); }),
        idle([this](bool value) { set_preview_automation(value); }),
        [this] {
            if (state.opening) return;
            snap_restore = 1;
            snap.setSelectedId(1, juce::sendNotificationSync);
            roll.set_typing_keyboard(false);
            set_preview_automation(false);
        }}));
    pages.push_back(std::make_unique<ProjectSettings>(theme, ProjectSettings::Link{
        [this] { return opens_last(); }, [this](bool value) { set_opens_last(value); },
        [this] { return autosave_minutes; }, [this](int minutes) { set_autosave_minutes(minutes); },
        [this] { return projects_folder().getFullPathName(); },
        [this] {
            // The folder need not exist yet, so the dialog starts at the nearest one that does.
            auto start = projects_folder();
            while (!start.isDirectory() && start != start.getParentDirectory()) start = start.getParentDirectory();
            file_dialog(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                        "Choose the folder for new projects", {}, start,
                        [this](const juce::File& folder) { set_projects_folder(folder); });
        },
        [this] {
            set_opens_last(false);
            set_autosave_minutes(default_autosave_minutes);
            set_projects_folder({});
        }}));
#ifdef _WIN32
    const auto set_live_start = [this](bool value) { if (preferences) preferences->setValue("localAccessAtStart", value); };
    pages.push_back(std::make_unique<AgentSettings>(theme, AgentSettings::Link{
        [this] { return live.enabled(); },
        [this] { return preferences && stored_flag(*preferences, "localAccessAtStart", false); },
        [this] { return notifications.is_enabled(); },
        [this] { return juce::String(notifications.summary()); },
        [this] {
            std::vector<AgentSettings::Client> clients;
            for (auto& [client, permissions] : live.connections()) clients.push_back({client, permissions});
            return clients;
        },
        [this](bool value) { dispatch(value ? live_enable : live_disable); }, set_live_start,
        [this](bool value) { set_notifications(value); }, [this] { dispatch(live_revoke); },
        // The access of now is not a preference. Ending it here could stop an agent at work.
        [this, set_live_start] {
            set_live_start(false);
            set_notifications(true);
        }}));
#endif
    auto* panel = new SettingsPanel(theme, std::move(pages));
    panel->opened = [this](const juce::String& name) { settings_section = name; };
    panel->close = [frame = window.get()] { frame->closeButtonPressed(); };
    settings_panel = panel;
    window->setContentOwned(panel, true);
    // The window lives outside the workspace, so it does not inherit the theme.
    window->setLookAndFeel(&theme);
    window->centreAroundComponent(this, window->getWidth(), window->getHeight());
    settings_window = std::move(window);
    panel->apply_theme();
    settings_window->setVisible(true);
    settings_window->toFront(true);
    panel->show(section);
}

void Workspace::edit_selection(int action) {
    const auto view = state.selection.editing(*state.view.project);
    std::vector<Command> commands;
    if (!state.selection.piano && state.selection.pattern_placement.value != 0) {
        const auto& project = *state.view.project;
        const auto item = std::ranges::find(project.pattern_placements, state.selection.pattern_placement, &PatternPlacement::id);
        if (item == project.pattern_placements.end()) return;
        if (action == make_unique) state.commit({MakePatternUnique{item->id}});
        else if (action == delete_selection) state.commit({RemovePatternPlacement{item->id}});
        else if (action == duplicate || action == duplicate_linked) {
            const auto* pattern = find_pattern(project, item->pattern);
            const auto ids = state.commit({DuplicatePatternPlacement{item->id,
                {item->start.value + pattern->length.value}, action == duplicate}});
            state.selection.pattern_placement = {ids.front()};
            state.publish();
        }
        return;
    }
    if (action == make_unique) {
        if (view.clip) state.commit({MakeUnique{view.clip->id}});
        return;
    }
    if (state.selection.piano && view.source && action != duplicate_linked) {
        const auto& clip = *view.source;
        if (action == select_all) {
            for (const auto& note : clip.notes) state.selection.notes.insert(note.id);
            state.publish();
            return;
        }
        if (action == copy_notes) {
            clipboard.clear();
            for (const auto& note : clip.notes)
                if (state.selection.notes.contains(note.id)) clipboard.push_back(note.data);
            if (!clipboard.empty()) report("Copied " + juce::String(clipboard.size()) + " MIDI notes", false);
            return;
        }
        if (action == paste_notes) {
            if (clipboard.empty()) return;
            const auto first = std::ranges::min(clipboard, {}, [](const auto& n) { return n.start.value; }).start.value;
            const auto at = view.clip ? std::max(std::int64_t{}, transport.position().value - view.clip->start.value) : 0;
            for (auto n : clipboard) {
                n.start.value = n.start.value - first + snap_to(at, roll.snap);
                commands.emplace_back(AddSourceNote{clip.id, n});
            }
        } else if (!state.selection.notes.empty()) {
            const std::vector<NoteId> notes(state.selection.notes.begin(), state.selection.notes.end());
            if (action == duplicate) commands.emplace_back(DuplicateSourceNotes{clip.id, notes});
            if (action == quantize_notes) {
                if (roll.snap == 0) { report("Choose a snap grid before quantizing."); return; }
                commands.emplace_back(QuantizeSourceNotes{clip.id, {roll.snap}, notes});
            }
            if (action == delete_selection)
                for (auto id : notes) commands.emplace_back(RemoveNote{id});
        }
        if (const auto created = state.commit(commands, state.view.revision); !created.empty()) {
            state.selection.notes.clear();
            for (const auto id : created) state.selection.notes.insert({id});
            state.publish();
        }
    } else {
        if (action == select_all) {
            for (const auto& track : state.view.project->tracks) {
                for (const auto& clip : track.clips) state.selection.clips.insert(clip.id);
                for (const auto& region : track.regions) state.selection.regions.insert(region.id);
            }
            state.publish();
            return;
        }
        if (action == delete_selection && state.selection.clips.empty() && state.selection.regions.empty() &&
            state.selection.track.value != 0)
            commands.emplace_back(RemoveTrack{state.selection.track});
        for (const auto id : state.selection.regions) {
            const Track* owner{};
            const auto* region = find_region(*state.view.project, id, &owner);
            if (!region) continue;
            if (action == delete_selection) commands.emplace_back(RemoveAudioRegion{id});
            else if (action == duplicate)
                commands.emplace_back(DuplicateAudioRegion{id, owner->id, arrangement.copy_place(*region)});
        }
        for (const auto id : state.selection.clips) {
            const auto found = locate(*state.view.project, id);
            if (action == duplicate && found.clip)
                commands.emplace_back(DuplicateClip{id, found.track->id, {found.clip->start.value + found.clip->length.value}});
            else if (action == duplicate_linked && found.clip)
                commands.emplace_back(DuplicateLinked{id, found.track->id, {found.clip->start.value + found.clip->length.value}});
            else if (action == delete_selection) commands.emplace_back(RemoveClip{id});
        }
        state.commit(commands, state.view.revision);
    }
}

bool Workspace::nudge(const juce::KeyPress& key) {
    const auto code = key.getKeyCode();
    const auto horizontal = (code == juce::KeyPress::rightKey) - (code == juce::KeyPress::leftKey);
    const auto vertical = (code == juce::KeyPress::upKey) - (code == juce::KeyPress::downKey);
    if (!horizontal && !vertical) return false;
    if (horizontal != 0 && !state.selection.piano && state.selection.pattern_placement.value != 0) {
        const auto& items = state.view.project->pattern_placements;
        const auto placed = std::ranges::find(items, state.selection.pattern_placement, &PatternPlacement::id);
        if (placed == items.end()) return false;
        const auto start = arrangement.snap_bars ?
            (horizontal > 0 ? state.meter().next_bar(placed->start) : state.meter().previous_bar(placed->start)) :
            Tick{placed->start.value + horizontal * std::max<std::int64_t>(1, arrangement.snap)};
        try { state.commit({MovePatternPlacement{placed->id, start}}); }
        catch (const std::exception& e) { report(error_text(e)); }
        return true;
    }
    // Selected audio items move by the grid step, or by a bar with bar snapping.
    if (horizontal != 0 && !state.selection.piano && !state.selection.regions.empty() && state.selection.clips.empty()) {
        std::vector<Command> moves;
        for (const auto& track : state.view.project->tracks)
            for (const auto& region : track.regions) {
                if (!state.selection.regions.contains(region.id)) continue;
                const auto target = arrangement.snap_bars ?
                    (horizontal > 0 ? state.meter().next_bar(region.start) : state.meter().previous_bar(region.start)) :
                    Tick{region.start.value + horizontal * std::max<std::int64_t>(1, arrangement.snap)};
                moves.emplace_back(MoveAudioRegion{region.id, track.id, {std::clamp<std::int64_t>(target.value, 0, max_tick - 1)}});
            }
        try { state.commit(moves, state.view.revision); } catch (const std::exception& e) { report(error_text(e)); }
        return true;
    }
    const auto view = state.selection.editing(*state.view.project);
    if (!view.source) return false;
    std::vector<Command> commands;
    if (state.selection.piano) {
        const auto dx = horizontal * std::max(std::int64_t{1}, roll.snap);
        const std::vector<NoteId> notes(state.selection.notes.begin(), state.selection.notes.end());
        if (!notes.empty())
            commands.emplace_back(MoveSourceNotes{view.source->id, {dx},
                vertical * (key.getModifiers().isShiftDown() ? 12 : 1), notes});
    } else if (horizontal != 0 && view.clip) {
        const auto anchor = view.clip->start;
        const auto delta = arrangement.snap_bars ?
            (horizontal > 0 ? state.meter().next_bar(anchor) : state.meter().previous_bar(anchor)).value - anchor.value :
            horizontal * std::max(std::int64_t{1}, arrangement.snap);
        for (auto id : state.selection.clips) {
            const auto v = locate(*state.view.project, id);
            if (v.clip) commands.emplace_back(MoveClip{id, v.track->id, {v.clip->start.value + delta}});
        }
    }
    try { state.commit(commands, state.view.revision); } catch (const std::exception& e) { report(error_text(e)); }
    return !commands.empty();
}


void Workspace::copy_items(bool cut) {
    if (arrangement.time_selection) { copy_time_selection(cut); return; }
    const auto& project = *state.view.project;
    const auto row = [&](TrackId id) {
        return static_cast<std::size_t>(std::ranges::find(project.tracks, id, &Track::id) - project.tracks.begin());
    };
    ItemClipboard copied;
    std::vector<Command> removal;
    for (const auto id : state.selection.clips) {
        const auto found = locate(project, id);
        if (!found.clip) continue;
        copied.clips.push_back({id, found.clip->source, found.clip->name, found.clip->start.value, row(found.track->id)});
        removal.emplace_back(RemoveClip{id});
    }
    for (const auto id : state.selection.regions) {
        const Track* owner{};
        const auto* region = find_region(project, id, &owner);
        if (!region) continue;
        copied.regions.push_back({*region, region->start.value, row(owner->id)});
        removal.emplace_back(RemoveAudioRegion{id});
    }
    if (copied.empty()) { report(cut ? "Select clips or audio items to cut." : "Select clips or audio items to copy."); return; }
    auto first = std::numeric_limits<std::int64_t>::max();
    auto top = std::numeric_limits<std::size_t>::max();
    for (const auto& clip : copied.clips) { first = std::min(first, clip.offset); top = std::min(top, clip.row); }
    for (const auto& region : copied.regions) { first = std::min(first, region.at); top = std::min(top, region.row); }
    for (auto& clip : copied.clips) { clip.offset -= first; clip.row -= top; }
    for (auto& region : copied.regions) { region.at -= first; region.row -= top; }
    const auto count = copied.clips.size() + copied.regions.size();
    if (cut) {
        state.commit(removal, state.view.revision);
        state.selection.clips.clear();
        state.selection.regions.clear();
        state.publish();
    }
    items = std::move(copied);
    report((cut ? "Cut " : "Copied ") + juce::String(static_cast<int>(count)) + (count == 1 ? " item" : " items"), false);
}

void Workspace::paste_items() {
    if (items.empty()) { report("Copy clips or audio items first."); return; }
    const auto& project = *state.view.project;
    auto base = state.selection.track.value ? std::ranges::find(project.tracks, state.selection.track, &Track::id) :
                                              project.tracks.end();
    if (base == project.tracks.end()) {
        // Without a selected track paste onto the topmost track the items came from, if it still exists.
        if (project.tracks.empty()) { report("Add a track before pasting."); return; }
        base = project.tracks.begin();
    }
    const auto origin = static_cast<std::size_t>(base - project.tracks.begin());
    const auto at = arrangement.snapped(transport.position().value);
    const auto target = [&](std::size_t row) -> const Track* {
        return origin + row < project.tracks.size() ? &project.tracks[origin + row] : nullptr;
    };
    std::vector<Command> commands;
    for (const auto& clip : items.clips) {
        const auto* track = target(clip.row);
        if (!track) { report("Not enough tracks below the selected track to paste. Add tracks or select a higher track."); return; }
        const Tick start{at + clip.offset};
        // A live clip is copied independently. A cut clip returns with its own pattern data.
        if (locate(project, clip.id).clip) commands.emplace_back(DuplicateClip{clip.id, track->id, start});
        else commands.emplace_back(PlaceSource{clip.source, track->id, clip.name, start});
    }
    for (const auto& region : items.regions) {
        const auto* track = target(region.row);
        if (!track) { report("Not enough tracks below the selected track to paste. Add tracks or select a higher track."); return; }
        commands.emplace_back(AddAudioRegion{track->id, region.data.asset, {at + region.at}, region.data.offset, region.data.frames});
    }
    std::set<ClipId> clips_before;
    std::set<AudioRegionId> regions_before;
    for (const auto& track : project.tracks) {
        for (const auto& clip : track.clips) clips_before.insert(clip.id);
        for (const auto& region : track.regions) regions_before.insert(region.id);
    }
    state.commit(commands, state.view.revision);
    // Select what was pasted. A cut clip is now placed, so later pastes copy it instead of linking.
    state.selection.clips.clear();
    state.selection.regions.clear();
    for (const auto& track : state.view.project->tracks) {
        for (const auto& clip : track.clips) {
            if (clips_before.contains(clip.id)) continue;
            state.selection.clips.insert(clip.id);
            for (auto& entry : items.clips)
                if (entry.source == clip.source && !locate(*state.view.project, entry.id).clip) entry.id = clip.id;
        }
        for (const auto& region : track.regions)
            if (!regions_before.contains(region.id)) state.selection.regions.insert(region.id);
    }
    // Restore item properties and fades in the same undo step.
    std::vector<Command> properties;
    std::set<AudioRegionId> matched;
    for (const auto& entry : items.regions) {
        const auto& d = entry.data;
        for (const auto& track : state.view.project->tracks)
            for (const auto& region : track.regions) {
                if (regions_before.contains(region.id) || matched.contains(region.id)) continue;
                if (region.asset != d.asset || region.offset != d.offset || region.frames != d.frames ||
                    region.start.value != at + entry.at) continue;
                matched.insert(region.id);
                if (d.gain || d.muted || d.reversed || d.colour)
                    properties.emplace_back(SetRegionProperties{region.id, d.gain, d.muted, d.reversed, d.colour});
                if (d.stretch != unit_stretch || d.pitch) properties.emplace_back(SetRegionTimePitch{region.id, d.stretch, d.pitch});
                if (d.fade_in || d.fade_out) properties.emplace_back(SetRegionFades{region.id, d.fade_in, d.fade_out});
                if (d.take_gain) properties.emplace_back(SetTakeGain{region.id, d.take_gain});
                // Alternates follow the active take; they keep their sources, offsets and gains.
                for (std::uint32_t i = 0; i < d.takes.size(); ++i) {
                    const auto& take = d.takes[i];
                    properties.emplace_back(AddTake{region.id, take.asset, take.offset, true});
                    properties.emplace_back(SetTakeGain{region.id, take.gain});
                }
                if (!d.takes.empty()) properties.emplace_back(SelectTake{region.id, 0});
                if (d.snap) properties.emplace_back(SetRegionSnap{region.id, d.snap}); // Last, because the edits above move it.
                goto next;
            }
    next:;
    }
    try { state.amend(properties); } catch (const std::exception& e) { report(error_text(e)); }
    state.selection.clip = state.selection.clips.empty() ? ClipId{} : *state.selection.clips.begin();
    state.publish();
}

void Workspace::copy_time_selection(bool cut) {
    const auto [from, to] = *arrangement.time_selection;
    const auto& project = *state.view.project;
    const auto& chosen = state.selection;
    const bool any = !chosen.clips.empty() || !chosen.regions.empty();
    const auto scoped = [&](const Track& track) { return any || !chosen.track.value || chosen.track == track.id; };
    std::vector<Command> splits;
    std::set<AudioRegionId> before, touched;
    ItemClipboard copied;
    std::size_t partial{};
    for (std::size_t row = 0; row < project.tracks.size(); ++row) {
        const auto& track = project.tracks[row];
        for (const auto& clip : track.clips) {
            if (!scoped(track) || (any && !chosen.clips.contains(clip.id))) continue;
            const auto end = clip.start.value + clip.length.value;
            if (clip.start.value >= from.value && end <= to.value)
                copied.clips.push_back({clip.id, clip.source, clip.name, clip.start.value - from.value, row});
            else if (clip.start.value < to.value && end > from.value) ++partial;
        }
        for (const auto& region : track.regions) {
            before.insert(region.id);
            if (!scoped(track) || (any && !chosen.regions.contains(region.id))) continue;
            const auto end = region_end(project, region).value;
            if (region.start.value >= to.value || end <= from.value) continue;
            touched.insert(region.id);
            for (const auto at : {to, from})
                if (region.start.value < at.value && at.value < end) splits.emplace_back(SplitAudioRegion{region.id, at});
        }
    }
    try {
        // Split a preview of the project to read the pieces inside the selection without changing it.
        const auto preview = state.preview(splits, state.view.revision, std::numeric_limits<std::size_t>::max());
        const auto& pieces = *preview.state.project;
        for (std::size_t row = 0; row < pieces.tracks.size(); ++row)
            for (const auto& region : pieces.tracks[row].regions) {
                if (before.contains(region.id) && !touched.contains(region.id)) continue;
                if (region.start.value >= from.value && region_end(pieces, region).value <= to.value)
                    copied.regions.push_back({region, region.start.value - from.value, row});
            }
    } catch (const std::exception& e) { report(error_text(e)); return; }
    if (copied.empty()) { report("No items in the time selection.", false); return; }
    if (cut && partial) {
        report("Cut can't split MIDI clips at the time selection edges. Select the audio items to cut.");
        return;
    }
    auto top = std::numeric_limits<std::size_t>::max();
    for (const auto& clip : copied.clips) top = std::min(top, clip.row);
    for (const auto& region : copied.regions) top = std::min(top, region.row);
    for (auto& clip : copied.clips) clip.row -= top;
    for (auto& region : copied.regions) region.row -= top;
    const auto count = static_cast<int>(copied.clips.size() + copied.regions.size());
    items = std::move(copied);
    if (cut) edit_time_selection(delete_time_selection);
    auto text = juce::String(cut ? "Cut " : "Copied ") + juce::String(count) + (count == 1 ? " item" : " items") +
                " from the time selection";
    if (partial) text << " (MIDI clips crossing its edges are not copied)";
    report(text, false);
}

void Workspace::glue_selection() {
    if (state.selection.regions.empty()) { report("Select audio items to glue.", false); return; }
    rack.cancel(); roll.cancel(); arrangement.cancel();
    // Alt+G composes the public audio-regions.glue operation (API-007): one command per track, one undo step.
    std::vector<Command> batch;
    for (const auto& track : state.view.project->tracks) {
        GlueAudioRegions glue;
        for (const auto& region : track.regions)
            if (state.selection.regions.contains(region.id)) glue.regions.push_back(region.id);
        if (!glue.regions.empty()) batch.emplace_back(std::move(glue));
    }
    std::vector<std::uint64_t> made;
    try {
        made = state.commit(batch, state.view.revision);
    } catch (const std::exception& e) { report(error_text(e)); return; }
    state.selection.clips.clear();
    state.selection.regions.clear();
    for (const auto id : made) state.selection.regions.insert(AudioRegionId{id});
    state.publish();
    report("Glued items on " + juce::String(static_cast<int>(made.size())) + (made.size() == 1 ? " track" : " tracks"), false);
}

} // namespace kj::ui
