#pragma once

#include "PresetWork.hpp"

#include <kj/persistence.hpp>
#include <kj/preset_library.hpp>
#include <kj/media_services.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <tuple>

namespace kj::ui {

struct EditorRecord {
    std::uint64_t channel{}, slot{};
    std::string type;
    EditorPhase phase{};
    bool pending{};
    const char* status() const {
        switch (phase) {
            case EditorPhase::opening: return "opening";
            case EditorPhase::open: return "open";
            case EditorPhase::unresponsive: return "not responding";
            case EditorPhase::failed: return "failed";
        }
        return "failed";
    }
    const char* reason() const {
        if (phase == EditorPhase::unresponsive) return "Editor did not respond within the deadline";
        if (phase == EditorPhase::failed) return "Editor unavailable. Uncommitted edits lost";
        return pending ? "Pending editor changes" : "";
    }
};

inline const std::vector<Insert>* find_chain(const Project& project, std::uint64_t channel) {
    if (channel == 0) return &project.master_inserts;
    for (const auto& group : project.groups) if (group.id.value == channel) return &group.inserts;
    for (const auto& track : project.tracks) if (track.id.value == channel) return &track.inserts;
    return nullptr;
}
inline bool effects_bypass(const Project& project, std::uint64_t channel) {
    for (const auto& group : project.groups) if (group.id.value == channel) return group.effects_bypass;
    for (const auto& track : project.tracks) if (track.id.value == channel) return track.effects_bypass;
    return project.master_effects_bypass;
}

// #245: the project does not hold these changes of open plug-in windows yet.
struct EditorConflict : Error {
    EditorConflict(const std::string& message, std::vector<EditorRecord> records)
        : Error(ErrorCode::conflict, message), editors(std::move(records)) {}
    std::vector<EditorRecord> editors;
};

struct ClipView {
    const Track* track{};
    const MidiClip* clip{};
    const MidiSource* source{};
};

inline ClipView locate(const Project& project, ClipId id) {
    for (const auto& track : project.tracks) {
        const auto found = std::ranges::find(track.clips, id, &MidiClip::id);
        if (found != track.clips.end()) return {&track, &*found, find_source(project, found->source)};
    }
    return {};
}

struct Selection {
    TrackId track;
    ClipId clip;
    std::set<ClipId> clips;
    std::set<AudioRegionId> regions;
    std::set<NoteId> notes;
    bool piano{};
    SourceId source;
    PatternId pattern;
    PatternLaneId pattern_lane;
    PatternPlacementId pattern_placement;
    bool editing_pattern_lane{};

    void choose(TrackId trackId, ClipId clipId, bool toggle) {
        if (source.value != 0) notes.clear();
        source = {};
        editing_pattern_lane = false;
        pattern_placement = {};
        track = trackId;
        if (clip != clipId) notes.clear();
        clip = clipId;
        if (!toggle) { clips.clear(); regions.clear(); }
        if (clipId.value == 0) return;
        if (toggle && clips.erase(clipId)) {
            clip = clips.empty() ? ClipId{} : *clips.begin();
            return;
        }
        clips.insert(clipId);
    }
    void choose_region(TrackId trackId, AudioRegionId id, bool toggle) {
        choose(trackId, {}, toggle);
        if (toggle && regions.erase(id)) return;
        regions.insert(id);
    }
    void choose_source(SourceId id) {
        clip = {};
        clips.clear();
        notes.clear();
        source = id;
        editing_pattern_lane = false;
        piano = true;
    }
    void choose_lane(PatternId pattern_id, const PatternLane& lane) {
        choose_source(lane.source);
        track = lane.track;
        pattern = pattern_id;
        pattern_lane = lane.id;
        editing_pattern_lane = true;
    }
    ClipView editing(const Project& project) const {
        if (source.value != 0) {
            const auto destination = std::ranges::find(project.tracks, track, &Track::id);
            return {editing_pattern_lane && destination != project.tracks.end() ? &*destination : nullptr,
                    nullptr, find_source(project, source)};
        }
        return locate(project, clip);
    }
    void reconcile(const Project& project) {
        if (pattern_placement.value != 0) {
            const auto placed = std::ranges::find(project.pattern_placements, pattern_placement, &PatternPlacement::id);
            if (placed == project.pattern_placements.end()) pattern_placement = {};
            else pattern = placed->pattern;
        }
        if (const auto* active = find_pattern(project, pattern)) {
            const auto lane = std::ranges::find(active->lanes, pattern_lane, &PatternLane::id);
            if (lane == active->lanes.end()) pattern_lane = {};
            else if (editing_pattern_lane) { source = lane->source; track = lane->track; }
        } else {
            pattern = {};
            pattern_lane = {};
        }
        if (editing_pattern_lane && pattern_lane.value == 0) {
            source = {};
            editing_pattern_lane = false;
        }
        if (!find_source(project, source)) source = {};
        std::erase_if(clips, [&](ClipId id) { return !locate(project, id).clip; });
        std::erase_if(regions, [&](AudioRegionId id) { return !find_region(project, id); });
        if (!locate(project, clip).clip) clip = clips.empty() ? ClipId{} : *clips.begin();
        const auto found = locate(project, clip);
        if (found.track) track = found.track->id;
        else if (std::ranges::find(project.tracks, track, &Track::id) == project.tracks.end()) track = {};
        if (const auto* active = editing(project).source) {
            std::erase_if(notes, [&](NoteId id) {
                return std::ranges::find(active->notes, id, &Note::id) == active->notes.end();
            });
        } else {
            notes.clear();
        }
    }
};

// Plug-ins that a host adapter discovered without loading them. Menus list them beside the catalog, and choosing one
// loads it into the catalog on first use. The adapter is registered at the composition root; without one the list
// is empty.
struct DeviceOffer {
    std::string type, name, publisher;
    bool instrument{};
    std::string fingerprint{};
};

// Loading one offered type in two parts: `work` is slow and may run on any thread, then `finish` publishes the
// result on the message thread and throws when the plug-in could not load. Both are empty when nothing is left to do.
struct DeviceLoad {
    std::function<void()> work, finish;
};

struct DeviceOffers {
    std::function<std::vector<DeviceOffer>()> list;
    // Loads an offered type into the catalog. Throws when the plug-in cannot be loaded.
    std::function<void(const std::string&)> prepare;
    // Starts the same load without blocking the message thread. Throws when nothing offers the type.
    std::function<DeviceLoad(const std::string&)> begin;

    static bool loaded(const DeviceCatalog& devices, std::string_view type) {
        return devices.find(type) || devices.processor_effect(type);
    }
    // Offers of one kind that the catalog does not hold yet.
    std::vector<DeviceOffer> pending(const DeviceCatalog& devices, bool instrument) const {
        if (!list) return {};
        auto offers = list();
        std::erase_if(offers, [&](const DeviceOffer& offer) {
            return offer.instrument != instrument || loaded(devices, offer.type);
        });
        return offers;
    }
    // Loads a type when it is offered and not loaded yet. Returns false when nothing offers it.
    bool ensure(const DeviceCatalog& devices, const std::string& type) const {
        if (loaded(devices, type)) return true;
        if (!list || !prepare) return false;
        const auto offers = list();
        if (std::ranges::find(offers, type, &DeviceOffer::type) == offers.end()) return false;
        prepare(type);
        return true;
    }
};

// The undo step of a switch, with a long name cut between characters.
inline std::string variant_step(const std::string& variant) {
    auto step = "Variant: " + variant;
    if (step.size() <= max_step_name_bytes) return step;
    auto end = max_step_name_bytes;
    while ((static_cast<unsigned char>(step[end]) & 0xC0) == 0x80) --end;
    step.resize(end);
    return step;
}

class WorkspaceState {
public:
    explicit WorkspaceState(const DeviceCatalog& catalog = empty_device_catalog) : devices(catalog) {
        replace(Project{"Untitled", 120'000, 1, {}});
    }

    void replace(Project project, std::filesystem::path destination = {},
                 std::shared_ptr<ProjectStorage> owner = {}) {
        require_synchronized();
        elsewhere.reset();
        visited.clear();
        auto updated = std::make_unique<Session>(std::move(project), devices, application_media_services());
        auto initial = updated->snapshot();
        session = std::move(updated);
        version_base.clear();
        ++generation;
        ++baseline;
        view = initial;
        saved = initial.project;
        path = std::move(destination);
        storage = std::move(owner);
        kept = {};
        waiting.clear(); // Whoever closes without saving leaves no trace in the history.
        opened = storage ? initial.project : nullptr;
        moment_due.reset();
        selection = {};
        publish();
    }

    // Where the working music comes from. Empty without a file to keep versions in.
    MusicOrigin origin() const {
        if (!storage) return {};
        const auto versions = storage->versions();
        const auto current = std::ranges::find(versions.variants, versions.current, &Variant::name);
        return {versions.current, current == versions.variants.end() ? std::string{} : current->head, version_base};
    }
    // HISTORY-006: other music takes the place of the working music in the open session. It is one undo step, which also
    // returns to the variant. Playback, selection and undo go on. The caller has checkpointed the working state.
    void switch_music(Project project, const MusicOrigin& to, const std::string& step) {
        require_synchronized();
        const auto here = origin();
        changing_music([&] {
            move_to(to, here, [&] { view = session->replace(view.revision, std::move(project), here, step).state; });
        });
    }

    // VARIANT-003 (ADR-139): an earlier moment takes the place of the song in every view and in playback, to look at and to
    // hear. A listening state: the song that the musician works on, its revision, its history and its file stay as they are,
    // and an edit is refused. `key` tells the caller which moment it is.
    void visit_moment(const std::shared_ptr<const Project>& music, std::string key) {
        require_synchronized();
        music_changing(true); // It may refuse.
        auto heard = *music;
        carry_solo(heard, *present().project); // Solo belongs to who is listening.
        if (!elsewhere) elsewhere.emplace(Shown{view, selection, indexed, use_counts, elapsed_index, meter_index, local_meter});
        // No revision of a session, so nothing takes this for the song.
        view = {std::make_shared<const Project>(std::move(heard)), ~Revision{} - ++visits};
        visited = std::move(key);
        publish();
        music_changed();
    }
    // Back to the song as it is now. The caller that puts other music in place at once does not show it.
    void leave_moment(bool show = true) {
        if (!elsewhere) return;
        if (show) music_changing(true);
        exchange_shown();
        elsewhere.reset();
        visited.clear();
        if (!show) return;
        publish();
        music_changed();
    }
    bool visiting() const { return elsewhere.has_value(); }
    const std::string& visited_moment() const { return visited; }
    // The song that the musician works on, also while an earlier moment is shown.
    const Snapshot& present() const { return elsewhere && !working ? elsewhere->view : view; }
    // Agents go on with the song while the musician looks at an earlier moment: for the life of this object the state is the
    // one of the song, and nothing on the screen changes.
    class Present {
    public:
        explicit Present(WorkspaceState& owner) : state(owner), active(owner.elsewhere && !owner.working) {
            if (!active) return;
            state.exchange_shown();
            state.working = true;
        }
        ~Present() {
            if (!active) return;
            state.working = false;
            state.exchange_shown();
        }
        Present(const Present&) = delete;
        Present& operator=(const Present&) = delete;

    private:
        WorkspaceState& state;
        const bool active;
    };

    // HISTORY-001: puts a stored version in place of the working project. The file on disk is unchanged,
    // so the workspace stays attached to it and reports unsaved changes against the saved state.
    void restore_version(Project project) {
        require_synchronized();
        leave_moment(false);
        carry_solo(project, *view.project); // Solo belongs to who is listening, not to the version.
        auto prepared = std::make_unique<Session>(std::move(project), devices, application_media_services());
        auto initial = prepared->snapshot();
        session = std::move(prepared);
        view = std::move(initial);
        version_base.clear();
        ++generation;
        selection = {};
        publish();
    }

    bool dirty() const {
        if (saved == present().project) return false;
        // Destructure every field so adding project state forces an explicit decision.
        // Undo preserves allocator high-water marks even when all musical changes are gone.
        const auto content = [](const Project& project) {
            const auto& [name, next_id, tracks, sources, next_source_id, tempos, meters, next_timing_id,
                         master_gain, assets, next_asset_id, patterns, placements, groups, master_inserts,
                         master_automation, master_effects_bypass, markers, relations, part_variants, parts, sounds, scripts, kept_audio] = project;
            return std::tie(name, tracks, sources, tempos, meters, master_gain, assets, patterns, placements,
                            groups, master_inserts, master_automation, master_effects_bypass, markers, relations, part_variants, parts, sounds, scripts, kept_audio);
        };
        const auto differs = [&](const Project& a, const Project& b) { return content(a) != content(b); };
        // Solo is saved with the project but is not an unsaved change (ADR-073).
        if (!any_solo(*saved) && !any_solo(*present().project)) return differs(*saved, *present().project);
        return differs(without_solo(*saved), without_solo(*present().project));
    }
    bool refers_to(const std::filesystem::path& destination) const {
        if (path.empty()) return false;
        std::error_code error;
        return path == destination || std::filesystem::equivalent(path, destination, error);
    }
    // What the musician sees: the file name once there is a file, else the name in the project.
    std::string display_name() const {
        const auto name = path.stem().u8string();
        return name.empty() ? present().project->name : std::string(name.begin(), name.end());
    }
    bool read_only() const { return !path.empty() && !storage; }
    bool save_as_required() const { return path.empty() || read_only(); }
    // With create_only the save fails with conflict when a project already exists at a new destination.
    void save(const std::filesystem::path& destination, bool create_only = false) {
        const auto snapshot = present().project;
        auto owner = storage;
        if (refers_to(destination)) {
            if (!owner) throw Error(ErrorCode::conflict, "Choose a different file for this read-only project.");
        } else {
            owner = std::make_shared<ProjectStorage>(destination);
            if (create_only) {
                const auto existing = owner->open();
                if (existing.saved || existing.candidate)
                    throw Error(ErrorCode::conflict, "A project with this name already exists.");
            }
        }
        // Allocate the new path before publishing so workspace bookkeeping can finish without I/O.
        auto published_path = owner->path();
        owner->save(*snapshot, ProjectStorage::OlderFile::keep_copy);
        // The undo history travels with the saved file. Losing it never fails the save itself.
        try {
            const auto entries = session->history();
            owner->save_undo({entries.undo, entries.redo});
        } catch (const std::exception&) {}
        saved = snapshot;
        ++baseline;
        path = std::move(published_path);
        if (storage != owner) {
            ++history_epoch;
            version_base.clear();
            session->forget_origins(); // The new file has variants of its own.
            kept = opened = {};
        }
        storage = std::move(owner);
        try_moment(Moment::save, "Saved");
    }

    // VARIANT-003 (ADR-138): keeps the working music as a moment of the variant that is open. Music that is an opened
    // older version, or continues from one, gets a line of its own, so the present of the variant stays where it was.
    // Without a file there is nowhere to keep it. The moments that wait are stored first.
    void keep_moment(Moment why, const std::string& name) {
        moment_due.reset();
        const auto music = present().project;
        if (!storage || (music == kept && waiting.empty())) return;
        const auto before = version_base.empty() ? origin().checkpoint : version_base;
        (void)store_waiting();
        const auto now = storage->keep_moment(*music, why, moment_text(name), "KJ", version_base);
        if (!version_base.empty()) version_base = now.id;
        kept = music;
        if (now.id == before) return;
        ++history_epoch;
        history_changed();
    }
    // The same when the work must go on without it. The musician hears of the first failure.
    void try_moment(Moment why, const std::string& name) {
        try {
            keep_moment(why, name);
            moments_failing = false;
        } catch (const std::exception&) {
            if (!std::exchange(moments_failing, true)) moment_error = std::current_exception();
        }
    }
    // Moments of work that is not saved stay in memory until a save, a name or a switch stores them. Closing without
    // saving therefore gives up all of them, and the disk is left alone while the musician works.
    struct WaitingMoment {
        std::shared_ptr<const Project> music;
        Moment why{};
        std::string name;
        std::int64_t created{}; // As in Checkpoint.
    };
    static constexpr std::size_t max_waiting_moments = 24;
    const std::vector<WaitingMoment>& waiting_moments() const { return waiting; }
    void hold_moment(Moment why, const std::string& name) {
        moment_due.reset();
        if (!storage || present().project == kept) return;
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
        if (waiting.size() == max_waiting_moments) waiting.erase(waiting.begin());
        waiting.push_back({present().project, why, moment_text(name), now.count()});
        kept = present().project;
        history_changed();
    }
    // Names a moment that has no checkpoint yet.
    static std::string waiting_key(const WaitingMoment& moment) { return "waiting " + std::to_string(moment.created); }
    // The checkpoint behind a key. A moment that waits is stored first, with the ones before and after it.
    std::string stored_moment(const std::string& key) {
        const auto found = std::ranges::find(waiting, key, waiting_key);
        if (found == waiting.end()) return key;
        const auto place = static_cast<std::size_t>(found - waiting.begin());
        return store_waiting()[place];
    }
    // Returns their checkpoints, in the same order.
    std::vector<std::string> store_waiting() {
        keep_opened();
        std::vector<std::string> ids;
        while (!waiting.empty()) {
            const auto& next = waiting.front();
            ids.push_back(storage->keep_moment(*next.music, next.why, next.name, "KJ", version_base, next.created).id);
            if (!version_base.empty()) version_base = ids.back();
            if (visited == waiting_key(next)) visited = ids.back();
            waiting.erase(waiting.begin());
        }
        return ids;
    }
    // Keeps a state that somebody named, on the line of the open variant.
    Checkpoint name_moment(const std::string& name, const std::string& author) {
        if (!storage) throw Error(ErrorCode::missing, "Save the project before adding a checkpoint");
        (void)store_waiting();
        auto result = storage->checkpoint(*present().project, name, author);
        kept = present().project;
        version_base.clear();
        return result;
    }
    // Gives an earlier moment a name. It then stays, at its place in time.
    Checkpoint name_earlier(const std::string& id, const std::string& name, const std::string& author) {
        if (!storage) throw Error(ErrorCode::missing, "Save the project before adding a checkpoint");
        auto result = storage->name_moment(id, name, author);
        if (visited == id) visited = result.id; // The same music under its name.
        return result;
    }
    // Goes on from an earlier moment in a variant of its own. The song as it is now stays on the variant that was open.
    void continue_from(const std::string& id, const std::string& name) {
        if (!storage) throw Error(ErrorCode::missing, "Save the project before adding a checkpoint");
        keep_moment(Moment::change_music, "Before trying " + name);
        switch_music(storage->open_version(id), {name, id, {}}, variant_step(name));
    }
    // Called often. Ten minutes after the first change that no moment holds, KJ holds one. `calm` is false while the
    // musician records or holds the mouse.
    void tick_moment(std::chrono::steady_clock::time_point now, bool calm) {
        if (!storage || present().project == kept || present().project == opened) return moment_due.reset();
        if (!moment_due) moment_due = now + moment_interval;
        if (calm && now >= *moment_due) hold_moment(Moment::interval, "While working");
    }
    static constexpr std::chrono::minutes moment_interval{10};
    // The first failure since the last moment that KJ could keep, once, or null.
    std::exception_ptr take_moment_error() { return std::exchange(moment_error, nullptr); }
    std::shared_ptr<ProjectStorage> writer() const { return storage; }
    std::vector<std::uint64_t> commit(std::span<const Command> commands, Revision base,
                                     std::size_t creation_limit = std::numeric_limits<std::size_t>::max()) {
        return commit_result(commands, base, creation_limit).created;
    }
    EditResult commit_result(std::span<const Command> commands, Revision base,
                             BatchLimits limits = {}, const HistoryStep* step = nullptr) {
        if (commands.empty()) return {view, {}};
        require_present();
        check_edit(commands);
        auto result = step ? session->commit(base, commands, limits, *step)
                           : session->commit(base, commands, limits);
        if (result.state.project != view.project) { // Solo keeps the revision.
            view = result.state;
            publish();
        }
        if (!result.missing_sounds.empty()) sounds_missing(result.missing_sounds);
        return result;
    }
    // Adds dependent commands to the latest undo step, such as removals of pieces a split just created.
    std::vector<std::uint64_t> amend(std::span<const Command> commands) { return amend_result(commands).created; }
    EditResult amend_result(std::span<const Command> commands) {
        if (commands.empty()) return {view, {}};
        require_present();
        check_edit(commands);
        auto result = session->amend(view.revision, commands);
        if (result.state.project != view.project) { // Solo keeps the revision.
            view = result.state;
            publish();
        }
        return result;
    }
    std::vector<std::uint64_t> commit(std::initializer_list<Command> commands) {
        return commit(commands, view.revision);
    }
    EditResult preview(std::span<const Command> commands, Revision base, std::size_t creation_limit) const {
        require_present();
        return session->preview(base, commands, creation_limit);
    }
    void history(bool redo, Revision base) {
        require_present();
        require_synchronized();
        const auto to = session->step_origin(redo);
        if (to && !storage) throw Error(ErrorCode::conflict, "This step belongs to another variant of a file that is no longer open");
        if (to && !waiting.empty()) try_moment(Moment::change_music, "Before going back"); // They belong to this line.
        const auto here = to ? origin() : MusicOrigin{};
        const auto step = [&] { view = redo ? session->redo(base, here) : session->undo(base, here); };
        if (!to) {
            step();
            return publish();
        }
        changing_music([&] {
            move_to(*to, here, step);
            ++history_epoch;
        });
    }
    void history(bool redo) { history(redo, view.revision); }
    // Reinstalls undo entries stored with the opened file.
    void restore_history(const ProjectStorage::UndoEntries& entries) {
        require_synchronized();
        session->restore_history({entries.undo, entries.redo});
        publish();
    }
    // The project at an earlier revision of this session, or null when it is no longer held.
    std::shared_ptr<const Project> past(Revision revision) const { return session->past(revision); }
    SessionHistory steps() const { return session->history(); }
    bool history_available(bool redo) const { return redo ? session->can_redo() : session->can_undo(); }
    std::string step_name(bool redo) const { return session->step_name(redo); }
    // Undo or redo would put other music in place and may change the variant.
    bool step_changes_music(bool redo) const { return session->step_origin(redo).has_value(); }
    void rename_variant(const std::string& name, const std::string& to) {
        storage->rename_variant(name, to);
        session->rename_origin(name, to);
    }
    void publish() {
        if (indexed != view.project) {
            if (!indexed || indexed->tempos != view.project->tempos)
                elapsed_index = TempoIndex::milliseconds(view.project->tempos);
            if (!indexed || indexed->meters != view.project->meters)
            {
                meter_index.emplace(view.project->meters);
                local_meter.emplace(std::span(view.project->meters).first(1));
            }
            use_counts.clear();
            for (const auto& track : view.project->tracks)
                for (const auto& clip : track.clips) ++use_counts[clip.source];
            for (const auto& pattern : view.project->patterns)
                for (const auto& lane : pattern.lanes) ++use_counts[lane.source];
            indexed = view.project;
        }
        selection.reconcile(*view.project);
        if (changed && !working) changed();
    }
    std::size_t uses(SourceId id) const {
        const auto count = use_counts.find(id);
        return count == use_counts.end() ? 0 : count->second;
    }
    const TempoIndex& elapsed() const { return *elapsed_index; }
    const MeterIndex& meter() const { return *meter_index; }
    const MeterIndex& pattern_meter() const { return *local_meter; }

    const DeviceCatalog& devices;
    PresetLibrary presets{default_preset_folder()}; // The folder that the catalog of the application reads.
    PresetWork preset_work;
    DeviceOffers offers;
    Snapshot view{};
    Selection selection;
    std::filesystem::path path;
    std::uint64_t generation{};
    std::uint64_t baseline{}; // Changes when a document is opened or saved: earlier unsaved work was kept or given up.
    std::string version_base;
    std::uint64_t history_epoch{};
    bool opening{}; // A project is being read or its plug-ins are loading.
    std::function<bool()> history_busy = [] { return false; };
    std::function<void()> history_changed = [] {};
    // Around every switch to other music, from the desktop or a live client. The first is told true before the change,
    // where it may refuse by throwing, and false when the change failed. The second follows the published change.
    std::function<void(bool)> music_changing = [](bool) {};
    std::function<void()> music_changed = [] {};
    std::function<void()> changed;
    std::function<void(const std::vector<std::string>&)> sounds_missing = [](const auto&) {}; // An applied preset named them.
    std::function<void(std::span<const Command>)> check_edit = [](auto) {};
    std::function<std::vector<EditorRecord>()> editors = [] { return std::vector<EditorRecord>{}; };
    std::function<bool()> editor_pending = [] { return false; };
    // The open plug-in windows whose changes the project does not hold. Asks each plug-in that still answers, because
    // some change without telling the host. Never waits for one that stopped answering.
    std::function<std::vector<EditorRecord>()> pending_editors = [] { return std::vector<EditorRecord>{}; };
    // Commits the changes of every open plug-in window. False when one could not be read.
    std::function<bool()> apply_editors = [] { return true; };

    struct EditorPlace { std::string device, channel; std::size_t position{}; }; // The position counts from 1, 0 for an instrument.
    EditorPlace editor_place(const EditorRecord& editor) const {
        const auto& project = *view.project;
        EditorPlace place{"The plug-in", editor.channel ? "" : "Master"};
        const auto named = [&](const auto& entries) {
            for (const auto& entry : entries) if (entry.id.value == editor.channel) place.channel = entry.name;
        };
        named(project.tracks);
        named(project.groups);
        const auto* provider = editor.slot ? devices.processor_effect(editor.type) : devices.find(editor.type);
        if (provider) place.device = provider->name;
        if (const auto* chain = editor.slot ? find_chain(project, editor.channel) : nullptr)
            for (std::size_t i = 0; i < chain->size(); ++i) if ((*chain)[i].id.value == editor.slot) place.position = i + 1;
        return place;
    }
    // Such as "Glue", slot 2 of "Drums".
    std::string describe_editor(const EditorRecord& editor) const {
        const auto place = editor_place(editor);
        return "\"" + place.device + "\", " + (editor.slot ? "slot " + std::to_string(place.position) : std::string("the instrument")) +
               " of \"" + place.channel + "\"";
    }
    [[noreturn]] void refuse_editors(std::vector<EditorRecord> pending) const {
        std::string message;
        for (const auto& editor : pending) {
            const bool silent = editor.phase == EditorPhase::unresponsive;
            message += (message.empty() ? "" : ". ") + describe_editor(editor) +
                       (silent ? " does not respond and may hold changes. Close its window, then try again"
                               : " has changes that are not applied. Apply them or close its window, then try again");
        }
        throw EditorConflict(message, std::move(pending));
    }
    void require_synchronized() const {
        if (auto pending = pending_editors(); !pending.empty()) refuse_editors(std::move(pending));
    }

private:
    // The music that the file had when it was opened, when the history does not hold it already.
    void keep_opened() {
        const auto music = std::exchange(opened, nullptr);
        if (!music || (music == present().project && waiting.empty())) return;
        (void)storage->keep_moment(*music, Moment::opened, "As opened", "KJ");
    }
    // Names of variants and clients can be as long as a name of a checkpoint.
    static std::string moment_text(std::string name) {
        if (name.size() <= max_version_name_bytes) return name;
        auto end = max_version_name_bytes;
        while (end && (static_cast<unsigned char>(name[end]) & 0xc0) == 0x80) --end;
        name.resize(end);
        return name;
    }

    // What the views read, so that an earlier moment and the song can change places at once.
    struct Shown {
        Snapshot view;
        Selection selection;
        std::shared_ptr<const Project> indexed;
        std::map<SourceId, std::size_t> use_counts;
        std::optional<TempoIndex> elapsed_index;
        std::optional<MeterIndex> meter_index, local_meter;
    };
    void exchange_shown() {
        std::swap(view, elsewhere->view);
        std::swap(selection, elsewhere->selection);
        std::swap(indexed, elsewhere->indexed);
        std::swap(use_counts, elsewhere->use_counts);
        std::swap(elapsed_index, elsewhere->elapsed_index);
        std::swap(meter_index, elsewhere->meter_index);
        std::swap(local_meter, elsewhere->local_meter);
    }
    void require_present() const {
        if (elsewhere && !working)
            throw Error(ErrorCode::conflict, "This is an earlier moment. Press Back to Now to edit the song, or Continue From Here to go on from this one");
    }

    template<class Change> void changing_music(Change&& change) {
        if (working) throw Error(ErrorCode::conflict, "The musician is listening to an earlier moment of the song. Try again later");
        music_changing(true);
        const bool visited_before = visiting();
        leave_moment(false);
        try { change(); }
        catch (...) {
            music_changing(false);
            if (visited_before) { publish(); music_changed(); }
            throw;
        }
        publish();
        music_changed();
    }

    // Selects the variant, then installs the music. When either fails, the variant and the music stay as they were.
    template<class Install> void move_to(const MusicOrigin& to, const MusicOrigin& here, Install&& install) {
        const bool moved = to.variant != here.variant;
        bool created = false;
        if (moved) {
            const auto versions = storage->versions();
            created = std::ranges::find(versions.variants, to.variant, &Variant::name) == versions.variants.end();
            // A variant removed since then comes back at the checkpoint that it had.
            if (created) storage->create_variant(to.variant, to.checkpoint);
            else storage->select_variant(to.variant);
        }
        try { install(); }
        catch (...) {
            if (moved) try {
                storage->select_variant(here.variant);
                if (created) storage->remove_variant(to.variant);
            } catch (const std::exception&) {} // Report why the music did not change.
            throw;
        }
        version_base = to.opened;
    }

    std::unique_ptr<Session> session;
    std::shared_ptr<const Project> saved;
    std::shared_ptr<const Project> kept;   // The music of the last moment.
    std::shared_ptr<const Project> opened; // Until the history holds it.
    std::vector<WaitingMoment> waiting;    // Oldest first.
    std::optional<std::chrono::steady_clock::time_point> moment_due;
    std::exception_ptr moment_error;
    bool moments_failing{};
    std::shared_ptr<ProjectStorage> storage;
    std::shared_ptr<const Project> indexed;
    std::map<SourceId, std::size_t> use_counts;
    std::optional<TempoIndex> elapsed_index;
    std::optional<MeterIndex> meter_index;
    std::optional<MeterIndex> local_meter;
    std::optional<Shown> elsewhere; // The song while an earlier moment is shown, and the moment while an agent works.
    std::string visited;
    std::uint64_t visits{};
    bool working{};
};

} // namespace kj::ui
