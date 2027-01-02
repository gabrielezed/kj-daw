#pragma once

#include "../arrangement/VariantTray.hpp"
#include "../inspector/Inspector.hpp"
#include "../inspector/EffectEditor.hpp"
#include "../inspector/InstrumentEditor.hpp"
#include "../piano_roll/PianoRoll.hpp"
#include "../patterns/PatternLibrary.hpp"
#include "../patterns/ChannelRack.hpp"
#include "../transport/Transport.hpp"
#include "Mixer.hpp"
#include "FxChain.hpp"
#include "CompareBar.hpp"
#include "../core/CompareTask.hpp"
#include "../components/PanelFrame.hpp"
#include "../components/KeyWatch.hpp"
#include "../components/KeysLamp.hpp"
#include "AssetLibrary.hpp"
#include "LibraryPanel.hpp"
#include "AudioRenderPanel.hpp"
#include "FolderList.hpp"
#include "RecoveryPanel.hpp"
#include "RenderPanel.hpp"
#include "SettingsPanel.hpp"
#include "RelationsPanel.hpp"
#include "SendChangesPanel.hpp"
#include "Versions.hpp"
#include "../components/SongSwitch.hpp"
#include "../components/DropHint.hpp"
#include "../core/Autosaver.hpp"
#include "../core/RecentFiles.hpp"
#include "../core/Splash.hpp"
#include "../core/WaveExportTask.hpp"
#ifdef _WIN32
#include "../core/LiveSession.hpp"
#include "../core/RequestNotifications.hpp"
#endif
#include <atomic>
#include <deque>
#include <thread>

namespace kj::ui {

class PhasePanel;

enum Action {
    new_project = 1, open_project, save, save_as, render_window, render_to_audio,
    undo, redo, select_all, copy_notes, paste_notes, duplicate, delete_selection, quantize_notes,
    add_track, inspector_view, piano_view, dark_theme, devices, play, stop, zoom_in, zoom_out, about,
    live_enable, live_review, live_review_import, live_review_file, live_revoke, live_disable, recover_project,
    pattern_library, duplicate_linked, make_unique,
    conductor_view, tempo_at_playhead, meter_at_playhead, instrument_view,
    mixer_view, export_reference_wave, assets_view, import_audio, library_view, channel_rack, rescan_plugins, import_tracks, add_child, split_items,
    mixer_dock, layout_producer, layout_engineer, go_start, go_end, plugin_folders, plugin_report,
    cut_items, toggle_snap, automation_view, track_taller, track_shorter, cycle_folder, reset_track_layout,
    versions_view, save_checkpoint, item_properties, relations_view, phase_view,
    split_time_selection, trim_time_selection, delete_time_selection, group_items, ungroup_items, glue_items, normalize_items, next_take, previous_take, implode_takes, try_part_variant,
    typing_keys, record_keys, automation_lanes_view, section_at_playhead, preview_automation, system_notifications,
    clear_recent, settings_view, recover_unsaved, record_audio, metronome_click, sample_folders,
    record_midi, replace_midi, recover_midi, count_recording, punch_recording, loop_recording,
    recent_project = 2000 // And the ones after it, one per entry of the list.
};

class Workspace final : public juce::Component, public juce::FileDragAndDropTarget, private juce::MenuBarModel, private juce::Timer {
public:
    explicit Workspace(const DeviceCatalog&, juce::PropertiesFile* preferences = nullptr, bool silent_audio = false);
    ~Workspace() override;
    void resized() override;
    void paint(juce::Graphics&) override;
    bool keyPressed(const juce::KeyPress&) override;
    bool keyStateChanged(bool) override;

    bool isInterestedInFileDrag(const juce::StringArray&) override;
    void fileDragMove(const juce::StringArray&, int, int) override;
    void fileDragExit(const juce::StringArray&) override;
    void filesDropped(const juce::StringArray&, int, int) override;
    void request_close(std::function<void()> continuation);
    // Like request_close, but also confirms when a clean project with material would be replaced.
    void request_replace(std::function<void()> continuation);
    void request_app_close(std::function<void()> continuation);
    void stop_live();
    // Turns local access on when the musician chose that for each start.
    void start_live();
    // PERSIST-002: keeps recovery copies of unsaved work in this folder and offers the ones that an ended KJ left there.
    void set_autosave(std::filesystem::path folder);
    // AUDIO-005: writes takes below this folder and offers the ones that an ended KJ left there.
    void set_recordings(std::filesystem::path folder);
    bool load(const juce::File& file, bool as_copy = false);
    // Shows the progress of a project given at launch until the main window can be used or has a question to ask.
    struct Startup {
        std::function<void(const LoadStep&)> step;
        std::function<void()> ready;
    };
    // Opens a project and its plug-ins without blocking the message thread. Editing, playback and live requests
    // wait until it has finished.
    void open(const juce::File& file, Startup startup = {});
    // A start without a file: the project used last when the musician chose that, otherwise the new one already here.
    void open_at_start(Startup startup);
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    void verify_export_close(Project, WaveDestination);
    bool capture(const juce::File& folder);
    void verify_project_files(const juce::File& run);
    void verify_settings(const juce::File& run);
    void verify_instrument_mode(const juce::File& run);
    void verify_audio_settings(const juce::File& run);
    int verify_recording(const juce::File& folder);
    int verify_recording_device(const juce::File& folder);
    bool verify(const juce::File& folder);
    bool verify_production(const juce::File& folder);
    bool verify_channel_rack(const juce::File& folder);
    bool verify_instrument(const juce::File& folder);
    bool verify_effect_panel(const juce::File& folder);
    void verify_assets_ui(const juce::File&, std::function<void(bool)> done, int step = 0);
    void verify_instrument_drops(const juce::File&, std::function<void(bool)> done);
    void verify_sample_analysis(const juce::File&, std::function<void(bool)> done, int phase = 0, int waits = 0);
    void verify_opening(DeviceCatalog&, const juce::File&, std::function<void(bool)> done);
    int verify_native(const juce::File& folder);
    int verify_held_keys(const juce::File& folder);
#ifdef KJ_ENABLE_LIVE_VERIFICATION
    int verify_live(const juce::File& folder, const juce::String& mode);
    int verify_instrument_interaction(const juce::File&, const std::string&);
    int verify_effect_live(const juce::File&, const std::string&, const std::string&);
    int verify_vst3_live(const juce::File& folder);
    void verify_timeline_ui(const juce::File&, std::function<void(bool)> done, int step = 0);
#endif
    int verify_device(const juce::File& folder);
    int verify_production_device(const juce::File& folder);
    int verify_long_export_device(const juce::File& fixture, const juce::File& folder);
    int verify_multicore(const juce::File& folder);
    int verify_multicore_device(const juce::File& folder, double secondsPerCase, double enduranceMinutes);
    int verify_phase(const juce::File& folder);
    int verify_phase_live(const juce::File& folder);
    int verify_phase_followup(const juce::File& folder);
    int verify_phase_jobs(const juce::File& folder);
#endif
    static juce::String build_details();

    std::function<void(juce::String)> title_changed;
    // Optional plug-in host registered at the composition root. It scans automatically and offers what it finds;
    // offered plug-ins load when first chosen or when the open project needs them.
    struct PluginHost {
        DeviceOffers offers;
        FolderHost folders;
        std::function<void()> rescan, show_report;
    };
    void set_plugin_host(PluginHost);
    // ADR-115: the folders of the sample library, without which Settings has no page for them.
    struct SampleHost {
        FolderHost folders;
        std::function<void()> rescan, open_own;
        SampleLibrary* library{}; // For the Library tab. It must outlive the workspace.
    };
    void set_sample_host(SampleHost);
    // Dedicated device panels. They must outlive the workspace.
    void set_device_panels(const DevicePanels& panels) { instrument_editor.panels = device_panels = &panels; }
    // The host's offers changed: load the plug-ins the open project needs.
    void plugins_changed();
    void plugin_status(juce::String text, bool error) { report(std::move(text), error); }
    using EditorFactory = std::function<EditorSession(
        const DeviceState&, std::function<void(DeviceState, std::optional<DeviceParameter>)>, std::function<void()>, std::function<void(juce::String)>)>;
    void set_device_editor(std::function<bool(const InstrumentProvider*)>, EditorFactory);
    void refresh_devices(std::string_view new_type);

private:
    class TimelineScroll final : public juce::ScrollBar, private juce::ScrollBar::Listener {
    public:
        TimelineScroll(Timeline& view, juce::Component& target)
            : juce::ScrollBar(false), timeline(view), canvas(target) {
            addListener(this);
            setAutoHide(false);
            setTitle("Scroll timeline");
        }
        ~TimelineScroll() override { removeListener(this); }
        void sync(double width, std::int64_t content) {
            const auto view = width / timeline.pixels_per_tick();
            if (view < 1.0) return;
            const auto from = timeline.offset;
            setRangeLimits(0.0, std::max(static_cast<double>(content), from + view), juce::dontSendNotification);
            setCurrentRange(from, view, juce::dontSendNotification);
        }
    private:
        Timeline& timeline;
        juce::Component& canvas;
        void scrollBarMoved(juce::ScrollBar*, double start) override {
            timeline.offset = std::clamp(start, 0.0, static_cast<double>(max_tick));
            canvas.repaint();
        }
    };

    class Splitter final : public juce::Component {
    public:
        explicit Splitter(const char* title = "Resize piano roll") {
            setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
            setTitle(title);
        }
        std::function<void(int)> moved;
        void mouseDown(const juce::MouseEvent& e) override { previous = e.getDistanceFromDragStartY(); }
        void mouseDrag(const juce::MouseEvent& e) override {
            const auto displacement = e.getDistanceFromDragStartY();
            if (moved) moved(displacement - previous);
            previous = displacement;
        }
    private:
        int previous{};
    };

    class Instruments final : public juce::ListBoxModel {
    public:
        explicit Instruments(Workspace& owner) : host(owner) {
            list.setRowHeight(44);
            list.setTitle("Track instruments");
        }
        int getNumRows() override { return static_cast<int>(host.state.view.project->tracks.size()); }
        void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) override {
            if (row < 0 || row >= getNumRows()) return;
            const auto& track = host.state.view.project->tracks[static_cast<std::size_t>(row)];
            const auto& p = host.theme.colors;
            g.fillAll(selected ? p.grid : p.panel);
            g.setColour(track_colour(track.id.value));
            g.fillRect(0, 1, 4, height - 2);
            text(g, track.name, {12, 3, width - 18, 19}, p.ink, 14, true);
            text(g, kj::device_label(host.state.devices, track.instrument), {12, 22, width - 18, 18}, p.muted);
        }
        void returnKeyPressed(int row) override {
            if (row >= 0 && row < getNumRows())
                host.show_instrument(host.state.view.project->tracks[static_cast<std::size_t>(row)].id);
        }
        void listBoxItemClicked(int row, const juce::MouseEvent&) override { returnKeyPressed(row); }
        Workspace& host;
        juce::ListBox list{"Track instruments", this};
    };
    juce::PropertiesFile* preferences;
    RecentFiles recent{preferences};
    std::filesystem::path titled; // The project file that the title and the recent list already show.
    Theme theme;
    WorkspaceState state;
    Transport transport;
#ifdef _WIN32
    LiveSession live{state, transport};
    juce::String live_status;
    std::unique_ptr<SystemNotifier> notifier = make_system_notifier();
    RequestNotifications notifications{*notifier};
    juce::Component::SafePointer<juce::AlertWindow> connection_dialog, import_dialog, file_review;
    std::string prompted_ticket, prompted_import_id, prompted_file_id;
    void update_notifications();
    void set_notifications(bool);
    juce::TextButton live_request{"Review Connection"};
    void show_live_request();
    juce::Label editor_wait;
    juce::TextButton editor_wait_apply{"Apply"}, editor_wait_close{"Close"};
    void show_editor_wait();
    void settle_editors(bool close);
    juce::TextButton script_stop{"Stop Script"};
    void show_script();
    void review_connection();
    void review_import();
    void review_file();
    void choose_file(const LiveSession::FileRequest&);
    void decide_file(const std::string& id, bool allow, const std::filesystem::path& chosen = {}, bool replace = false);
#endif
    Arrangement arrangement;
    PianoRoll roll;
    Inspector inspector;
    InstrumentEditor instrument_editor{state, theme};
    Mixer mixer{state, theme};
    std::optional<TrackId> audition_track;
    DeviceState audition_instrument{};
    PatternLibrary patterns{state, theme};
    ChannelRack rack{state, theme};
    AssetLibrary assets{state, theme};
    std::unique_ptr<LibraryPanel> sounds;
    void add_library_sound(const LibrarySound&, bool on_track);
    std::unique_ptr<juce::CallOutBox> properties_popup;
    void request_editor_close(bool effect, bool discard, std::function<void()> resume = {});
    void service_editor(EditorSession&, bool effect);
    std::optional<EditorRecord> pending_editor(bool effect) const;
    bool synchronize_editor(EditorSession&, bool effect);
    EditorFactory editor_factory;
    EditorSession editor_session;
    const Project* checkpoint_source{};
    std::optional<DeviceParameter> delivered_edit;
    TrackId edited_track{};
    DeviceState editor_base;
    std::uint64_t editor_generation{}, editor_window_id{};
    bool applying_device{};
    void show_device_editor(TrackId);
    bool synchronize_device(bool close);
    void withdraw_editor_preview();
    void close_device_editor();
    void apply_device_checkpoint(DeviceState, std::optional<DeviceParameter>);
    std::function<bool(const InstrumentProvider*)> editor_available;
    FxChain fx_chain{state, theme};
    // #239: the chain and the native effect that is open, as panels over the workspace.
    PanelFrame chain_panel{theme}, effect_panel{theme}, instrument_panel{theme};
    bool chain_placed{}, effect_placed{}, instrument_placed{}; // Later openings keep the place that the musician chose.
    juce::TooltipWindow tips{this};
    juce::Rectangle<int> panel_room() const;
    void close_chain();
    void title_effect_panel();
    std::unique_ptr<juce::DocumentWindow> settings_window, relations_window, send_window, recovery_window, render_view, audio_render_view;
    RenderPanel* render_panel{}; // Lives in render_view while it is open.
    RenderSettings render_settings;
    SettingsPanel* settings_panel{}; // Lives in settings_window while it is open.
    juce::String settings_section; // The section opened last.
    void show_render();
    void refresh_render();
    void start_render();
    // RENDER-001 Render to Audio. The panel lives in audio_render_view while it is open.
    AudioRenderPanel* audio_render_panel{};
    AudioRenderSettings audio_render_settings;
    void show_audio_render(std::uint64_t channel, bool items);
    void refresh_audio_render();
    void start_audio_render();
    // Null while another render or export runs. Throws when the request cannot be rendered.
    std::shared_ptr<AudioRenderTask> run_audio_render(std::shared_ptr<const Project>, ChannelRenderRequest, RenderPlacement,
                                                      bool requested_by_client);
    void finish_audio_render(std::shared_ptr<AudioRenderTask>);
    void begin_export_progress(const char* cancel_label);
    void end_export_progress();
    // HISTORY-001 versions. The panel lives in versions_window while it is open.
    std::unique_ptr<PanelFrame> versions_window;
    VersionsPanel* versions_panel{};
    SendChangesPanel* send_panel{}; // Lives in send_window while it is open.
    RelationsPanel* relations_panel{}; // Lives in relations_window while it is open.
    std::unique_ptr<juce::DocumentWindow> phase_window;
    PhasePanel* phase_panel{}; // Lives in phase_window while it is open.
    void show_versions();
    void show_relations();
    void show_phase();
    void show_send_changes(const Mixer::SoundPlace& place);
    void refresh_versions();
    void select_variant(const std::string& name);
    // The version left behind keeps the working state, and the musician goes on with a copy. Without a name it gets a free one.
    bool try_variant(std::string name = {});
    bool version_action(const std::function<void(ProjectStorage&)>& action);
    void change_music(ProjectStorage&, const std::string& checkpoint, MusicOrigin to, const std::string& reason, const std::string& step);
    EditorSession fx_session;
    std::uint64_t fx_owner{}, fx_editor_id{}, fx_generation{};
    SlotId fx_slot{};
    DeviceState fx_base;
    bool applying_fx{};
    void show_fx(std::uint64_t channel);
    void show_fx_editor(std::uint64_t channel, SlotId);
    EditorSession descriptor_editor(
        const InstrumentProvider&, const DeviceState&, std::uint64_t channel, SlotId, std::uint64_t window_id);
    void show_fx_sources();
    juce::Component::SafePointer<EffectEditor> fx_controls; // The open editor when KJ draws it.
    const DevicePanels* device_panels{};
    // The place in the readings of the effect whose editor is open. A new instance starts again.
    std::weak_ptr<const ProcessorLane> fx_measured;
    std::uint64_t fx_measured_entry{}, fx_heard_frame{};
    void show_fx_readings();
    void close_fx_editor();
    void refresh_fx();
    PluginHost plugin_host;
    SampleHost sample_host;
    struct Document;
    struct PluginBatch;
    static Document read_document(const std::filesystem::path&, std::shared_ptr<ProjectStorage> owner);
    bool present(Document);
    // PERSIST-002 autosave. The panel lives in recovery_window while it is open.
    static constexpr int default_autosave_minutes = 2;
    int autosave_minutes{default_autosave_minutes}; // Zero is off.
    std::unique_ptr<Autosaver> autosaver;
    RecoveryPanel* recovery_panel{};
    std::future<std::vector<AutosaveInfo>> recovery_scan;
    std::optional<std::vector<AutosaveInfo>> recovery_found; // Waits until the window can show a question.
    bool recovery_asked{};
    void set_autosave_minutes(int);
    juce::File projects_folder() const; // Holds one folder for each project that an agent saves first.
    void set_projects_folder(const juce::File&); // Empty for the default.
    bool opens_last() const;
    void set_opens_last(bool);
    void tick_autosave();
    void find_unsaved_work(bool asked);
    void show_unsaved_work(std::vector<AutosaveInfo>);
    void save_unsaved_work(const AutosaveInfo&);
    void delete_unsaved_work(const AutosaveInfo&);
    void open_unsaved_work(const AutosaveInfo&);
    struct RecoveredDocument;
    void recovered(RecoveredDocument);
    void opened(Document);
    void begin_opening(const LoadStep&);
    void show_step(const LoadStep&);
    void end_opening();
    void rescan_project_plugins();
    // Device types of the project that are not loaded, with where the project uses them.
    std::vector<std::pair<std::string, juce::String>> unloaded_devices() const;
    void load_project_plugins(bool opening);
    void plugins_loaded(PluginBatch&);
    void report_plugins();
    Startup startup;
    std::unique_ptr<OpeningPanel> opening_panel;
    std::map<std::string, std::pair<std::string, juce::String>> plugin_failures; // Type to fingerprint and error.
    std::uint64_t plugins_generation{};
    bool reading_document{}, plugins_scanned{}, plugins_loading{}, plugins_again{};
    std::jthread open_job, plugin_job;
    const Insert* find_insert(std::uint64_t channel, SlotId) const;
    juce::MenuBarComponent menu;
    class BrowserDivider final : public juce::Component {
    public:
        explicit BrowserDivider(Workspace& parent) : host(parent) {
            setTitle("Resize browser");
            setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
        }
        void mouseDown(const juce::MouseEvent&) override { start = getX(); }
        void mouseDrag(const juce::MouseEvent& e) override {
            host.browser_width = std::clamp(start + e.getDistanceFromDragStartX(), 248, 420);
            host.resized();
        }
        void mouseDoubleClick(const juce::MouseEvent&) override { host.browser_width = default_browser_width; host.resized(); }
    private:
        Workspace& host;
        int start{};
    };
    BrowserDivider divider{*this};
    static constexpr int default_browser_width = 256, default_editor_height = 285, default_dock_height = 360, default_rack_height = 320;
    int browser_width{default_browser_width};
    Splitter splitter, dock_splitter{"Resize docked mixer"};
    class RackWindow final : public juce::DocumentWindow {
    public:
        RackWindow() : DocumentWindow("Channel Rack", juce::Colours::black, closeButton, false) {
            setResizable(true, true);
            setResizeLimits(720, 210, 2400, 1200);
            setTitleBarHeight(27);
        }
        void closeButtonPressed() override { if (dismiss) dismiss(); }
        std::function<void()> dismiss;
    } rack_window;
    juce::TextEditor track_name;
    void name_track(TrackId parent, int y);
    void select_track(TrackId);
    TimelineScroll arrange_scroll, roll_scroll;
    juce::TextButton start_button{"Start"}, end_button{"End"};
    juce::TextButton play_button{"Play"}, stop_button{"Stop"}, take_button{"Record"}, click_button{"Click"}, add_button{"+ Track"},
        arrange_zoom_out{"-"}, arrange_zoom_in{"+"}, roll_zoom_out{"-"}, roll_zoom_in{"+"},
        record_button{"Step"},
        piano_button{"Piano Roll"}, patterns_button{"Patterns"}, assets_button{"Assets"}, library_button{"Library"},
        conductor_button{"Conductor"}, audio_button{"Audio"};
    LampButton punch_button{theme, "PUNCH", "Punch: record only inside the time selection, with up to one bar before it"},
        loop_button{theme, "LOOP", "Loop recording: repeat the time selection and keep every pass as a take"};
    KeysLamp keys_button{theme};
    KeyWatch key_watch{*this};
    TrackId keys_track{};
    TempoPoint tempo_point{};
    PatternId tempo_edit_loop{};
    juce::ComboBox snap, tool, lane_height, key_tonic, key_scale;
    juce::Label position, elapsed, effective_tempo, meter, arrange_title, context, key_status, status, device_label;
    PitchMappingCache key_mapping;
    void sync_piano_key_check();
    juce::Label export_status;
    juce::TextButton export_cancel{"Cancel Export"};
    double export_fraction{-1.0};
    juce::ProgressBar export_progress{export_fraction};
    std::unique_ptr<juce::FileChooser> chooser;
    std::shared_ptr<WaveExportTask> active_export;
    std::shared_ptr<AudioRenderTask> active_render; // Shares export_job and the progress row with exports.
    // VARIANT-004: while it is set, the renders play in place of the song.
    struct Comparison {
        std::shared_ptr<CompareTask> task;
        std::size_t heard{};
        bool match{true};
        std::shared_ptr<const Project> music;
    };
    std::shared_ptr<CompareTask> active_compare; // Shares export_job and the progress row too.
    std::optional<Comparison> comparison;
    CompareBar compare_bar{theme};
    std::unique_ptr<VariantTray> tray; // The versions of one place, below the arrangement.
    bool tray_open{}; // The full mixer hides it.
    void show_versions_of(const VariantPlace&);
    // Beside what plays now, the song after `choice`.
    void compare(const Command& choice, const juce::String& now, const juce::String& other);
    // ADR-134: the render that a version of the song keeps, to hear it also without its plug-ins.
    void keep_audio(VariantId);
    void hear_kept(VariantId);
    void compare_kept(VariantId);
    void begin_compare(std::shared_ptr<CompareTask>, TickRange);
    void finish_compare(std::shared_ptr<CompareTask>);
    void hear_mix(std::size_t side);
    void match_mixes(bool);
    void refresh_compare();
    void stop_comparing(bool use = false);
    std::function<void()> close_after_export;
    std::jthread export_job;
    std::jthread asset_job;
    std::vector<NoteData> clipboard;
    // Arrangement items copied with Ctrl+C or Ctrl+X. Positions are relative to the earliest item and
    // tracks to the topmost one, so a paste lands at the playhead on the selected track.
    struct ItemClipboard {
        struct Clip { ClipId id; SourceId source; std::string name; std::int64_t offset; std::size_t row; };
        // The whole region, so a paste keeps gain, mute, reverse, colour and fades.
        struct Region { AudioRegion data; std::int64_t at; std::size_t row; };
        std::vector<Clip> clips;
        std::vector<Region> regions;
        bool empty() const { return clips.empty() && regions.empty(); }
    } items;
    int snap_restore{1}; // Last snap resolution, restored when snapping is toggled back on.
    void copy_items(bool cut);
    // Copies the parts of audio items inside the time selection, and MIDI clips wholly inside it.
    void copy_time_selection(bool cut);
    // Renders the selected audio items of each track into one new item and asset, as one undo step.
    void glue_selection();
    void paste_items();
    juce::String message;
    bool warning{};
    bool export_busy{};
    bool asset_busy{};
    bool dark{true};
    bool show_piano{true};
    bool show_patterns{};
    bool show_assets{}, show_library{};
    bool show_mixer{};
    bool dock_mixer{};
    int dock_height{default_dock_height};
    juce::ComboBox layout_choice;
    void apply_layout(int preset);
    bool show_rack{};
    bool show_instruments{};
    Instruments instruments{*this};
    juce::TextButton production_button{"Production"}, mixing{"Mixing"}, instruments_button{"Instruments"},
        rack_button{"Rack"}, notes_button{"Notes"};
    juce::Label project_title, playback_target;
    SongSwitch song_switch{theme};
    // O held: Original plays in place of the chosen variant. A listening state, so the project does not change.
    struct HeardOriginal {
        std::shared_ptr<const Project> base, music;
        int key;
    };
    std::optional<HeardOriginal> heard_original;
    void hear_original(int key);
    void stop_original();
    void show_heard();
    const std::shared_ptr<const Project>& sounding() const {
        if (comparison && comparison->music) return comparison->music;
        return heard_original && heard_original->base == state.view.project ? heard_original->music : state.view.project;
    }
    juce::Rectangle<int> title_area; // Shared by the project name and the switch.
    void place_title();
    int lower_height{default_editor_height};
    // UX-006: the Piano Roll opens large and the docked mixer steps aside until it closes.
    bool piano_open{};
    int rack_height{default_rack_height};
    bool rack_positioned{};
    std::uint64_t current_generation{};
    Revision layout_revision{~Revision{}};
    std::optional<Revision> tempo_edit_base;
    std::int64_t layout_end{bar * 8}, clip_end{bar};

    juce::StringArray getMenuBarNames() override;
    juce::PopupMenu getMenuForIndex(int index, const juce::String&) override;
    void menuItemSelected(int action, int) override {
        if (action == add_track) {
            show_mixer = false;
            resized();
            name_track({}, ruler_height);
        } else dispatch(action);
    }
    void timerCallback() override;
    void dispatch(int action);
    void refresh();
    void update_title();
    void open_recent(int index);
    void report(juce::String text, bool error = true);
    void show_recovery(std::shared_ptr<ProjectStorage>, bool has_saved);
    void show_read_only(const std::filesystem::path&, Project, juce::String reason);
    void change_theme();
    void tempo_entered();
    void save_project_to(const std::filesystem::path&, std::function<void()> continuation = {});
    void save_action(bool choose, std::function<void()> continuation = {});
    void file_dialog(int flags, juce::String title, juce::String wildcard, juce::File location,
                     std::function<void(const juce::File&)> continuation);
    void export_to(const juce::File&, bool stereo = true);
    void start_wave_export(WaveDestination, bool stereo, bool replace);
    std::shared_ptr<WaveExportTask> run_wave_export(WaveDestination, std::shared_ptr<const Project>, RenderConfig, bool replace,
                                                    const WaveExportOptions& = {});
    // Writes separate tracks into a new folder. Throws when the choice holds nothing to write.
    std::shared_ptr<WaveExportTask> run_track_export(const std::filesystem::path& folder, std::shared_ptr<const Project>, RenderConfig,
                                                     const TrackExportOptions&);
    // Writes one whole mix for each of these variants into a new folder. None takes the suggested ones.
    std::shared_ptr<WaveExportTask> run_version_export(const std::filesystem::path& folder, std::shared_ptr<const Project>, RenderConfig,
                                                       const std::vector<VariantId>&, const WaveExportOptions&);
    using ExportWork = std::function<void(WaveExportTask&, const std::function<void(ExportProgress)>&)>;
    // Runs one export on the background thread, or returns null while another one runs.
    std::shared_ptr<WaveExportTask> run_export(const std::filesystem::path&, std::shared_ptr<const Project>, const RenderConfig&,
                                               const std::string& format, ExportWork);
    void confirm_replace(const WaveDestination&, std::function<void()> proceed);
    void finish_wave_export(std::shared_ptr<WaveExportTask>);
    void cancel_wave_export();
    void update_export_progress();
    // The insert binding that takes an imported file, in the same undo step.
    // Slot zero is the instrument of the track.
    struct AudioTarget { std::uint64_t channel; SlotId slot; std::string binding; };
    // Where files that are dropped at a point go: into the instrument there, or on new tracks.
    struct DropPlace {
        std::optional<AudioTarget> target;
        Tick tick{};
        juce::Rectangle<int> area;
        juce::Range<int> line;
        juce::String words;
        bool possible{true};
    };
    DropPlace drop_place(const juce::StringArray&, juce::Point<int>);
    DropHint drop_hint{theme};
    void choose_assets(AudioAssetId restore = {}, std::optional<Tick> drop = {}, std::optional<AudioTarget> target = {});
    void import_assets(juce::Array<juce::File>, AudioAssetId, std::uint64_t generation, Revision base, std::optional<Tick> drop = {},
                       std::optional<AudioTarget> target = {});
    void show_settings(const juce::String& section);
    void set_dark(bool);
    void set_preview_automation(bool);
    void set_multicore_playback(bool);
    void reset_layout();
    void edit_time_selection(int action);
    void remember_audio_device();

    // Recording (WorkspaceRecording.cpp).
    struct PendingTake {
        FinishedTake take;
        std::uint64_t generation{};
        bool recovered{};
        // The worker reads the files. Null where one could not be read.
        std::vector<std::shared_ptr<const AudioAssetContent>> contents;
        juce::String failure;
    };
    void toggle_midi();
    void finish_midi(bool recover = false);
    void paintOverChildren(juce::Graphics&) override;
    bool replace_input{};
    Revision midi_base{};
    std::shared_ptr<Transport::MidiPass> pending_midi;
    void toggle_recording();
    void tick_recording();
    void arm_track(TrackId, bool list, juce::Component& at);
    void choose_input(TrackId, juce::Component& at);
    void set_input(TrackId, const TrackInput&);
    void set_metronome(bool);
    void set_recording_mode(RecordingMode); // The mode that is on already turns off.
    // Ends a running take and puts every take into the project before it closes.
    void settle_takes();
    void start_take_job();
    void commit_take(PendingTake&);
    void offer_recovered_takes();
    void add_recovered_takes();
    void load_input_timing();
    void store_input_timing();
    std::filesystem::path recordings_folder;
    std::unique_ptr<RecordingStore> recordings;
    std::deque<PendingTake> pending_takes; // The first one is being read while `take_job` runs.
    std::jthread take_job;
    std::atomic<bool> take_read{};
    struct KeptTake { std::filesystem::path file; std::uint64_t generation; AudioAssetId asset; };
    std::vector<KeptTake> kept_takes; // In the project, which is not saved yet.
    bool recovered_offered{};
    unsigned take_number{};
    std::uint64_t timed_device{~std::uint64_t{}};
    void show_properties(juce::Point<int> anchor);
    void close_properties();
    void close_instrument();
    void size_instrument();
    void show_instrument(TrackId);
    void show_channel_rack();
    void audition_note(unsigned pitch, unsigned velocity, TrackId);
    // Instrument mode: the track that the computer keyboard plays, or nothing when it has no instrument.
    const Track* played_track() const;
    void show_keys();
    void edit_selection(int action);
    void split_at_playhead();
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    struct OpeningCase;
    static bool guarded(const std::function<void()>&, const juce::File&);
    std::shared_ptr<OpeningCase> opening_case;
    std::optional<int> scripted_replace;
    std::optional<unsigned> cancelled_save_prompts;
#endif
    bool nudge(const juce::KeyPress&);
};

} // namespace kj::ui
