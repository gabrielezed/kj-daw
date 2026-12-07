#pragma once

#include <kj/persistence.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>

namespace kj::ui {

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
    std::set<NoteId> notes;
    bool piano{};
    SourceId source;

    void choose(TrackId trackId, ClipId clipId, bool toggle) {
        if (source.value != 0) notes.clear();
        source = {};
        track = trackId;
        if (clip != clipId) notes.clear();
        clip = clipId;
        if (!toggle) clips.clear();
        if (clipId.value == 0) return;
        if (toggle && clips.erase(clipId)) {
            clip = clips.empty() ? ClipId{} : *clips.begin();
            return;
        }
        clips.insert(clipId);
    }
    void choose_source(SourceId id) {
        clip = {};
        clips.clear();
        notes.clear();
        source = id;
        piano = true;
    }
    ClipView editing(const Project& project) const {
        if (source.value != 0) return {nullptr, nullptr, find_source(project, source)};
        return locate(project, clip);
    }
    void reconcile(const Project& project) {
        if (!find_source(project, source)) source = {};
        std::erase_if(clips, [&](ClipId id) { return !locate(project, id).clip; });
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

class WorkspaceState {
public:
    explicit WorkspaceState(const DeviceCatalog& catalog = empty_device_catalog) : devices(catalog) {
        replace(Project{"Untitled", 120'000, 1, {}});
    }

    void replace(Project project, std::filesystem::path destination = {},
                 std::shared_ptr<ProjectStorage> owner = {}, bool migrate = false) {
        auto updated = std::make_unique<Session>(std::move(project), devices);
        auto initial = updated->snapshot();
        session = std::move(updated);
        ++generation;
        view = initial;
        saved = initial.project;
        path = std::move(destination);
        storage = std::move(owner);
        needs_migration = migrate;
        selection = {};
        publish();
    }

    bool dirty() const {
        const auto& a = *saved;
        const auto& b = *view.project;
        return saved != view.project && (a.name != b.name || a.tempos != b.tempos || a.meters != b.meters ||
                                         a.tracks != b.tracks || a.sources != b.sources || a.master_gain != b.master_gain ||
                                         a.assets != b.assets);
    }
    bool refers_to(const std::filesystem::path& destination) const {
        if (path.empty()) return false;
        std::error_code error;
        return path == destination || std::filesystem::equivalent(path, destination, error);
    }
    bool read_only() const { return !path.empty() && !storage; }
    bool save_as_required() const { return read_only() || needs_migration; }
    void save(const std::filesystem::path& destination) {
        const auto snapshot = view.project;
        auto owner = storage;
        if (refers_to(destination)) {
            if (!owner) throw Error(ErrorCode::conflict, "Choose a different file for this read-only project.");
        } else {
            owner = std::make_shared<ProjectStorage>(destination);
        }
        // Allocate the new path before publishing so workspace bookkeeping can finish without I/O.
        auto published_path = owner->path();
        owner->save(*snapshot);
        saved = snapshot;
        path = std::move(published_path);
        storage = std::move(owner);
        needs_migration = false;
    }
    std::shared_ptr<ProjectStorage> writer() const { return storage; }
    std::vector<std::uint64_t> commit(std::span<const Command> commands, Revision base,
                                     std::size_t creation_limit = std::numeric_limits<std::size_t>::max()) {
        return commit_result(commands, base, creation_limit).created;
    }
    EditResult commit_result(std::span<const Command> commands, Revision base,
                             std::size_t creation_limit = std::numeric_limits<std::size_t>::max()) {
        if (commands.empty()) return {view, {}};
        auto result = session->commit(base, commands, creation_limit);
        if (result.state.revision != view.revision) {
            view = result.state;
            publish();
        }
        return result;
    }
    std::vector<std::uint64_t> commit(std::initializer_list<Command> commands) {
        return commit(commands, view.revision);
    }
    EditResult preview(std::span<const Command> commands, Revision base, std::size_t creation_limit) const {
        return session->preview(base, commands, creation_limit);
    }
    void history(bool redo, Revision base) {
        view = redo ? session->redo(base) : session->undo(base);
        publish();
    }
    void history(bool redo) { history(redo, view.revision); }
    bool history_available(bool redo) const { return redo ? session->can_redo() : session->can_undo(); }
    void publish() {
        if (indexed != view.project) {
            if (!indexed || indexed->tempos != view.project->tempos)
                elapsed_index = TempoIndex::milliseconds(view.project->tempos);
            if (!indexed || indexed->meters != view.project->meters)
                meter_index.emplace(view.project->meters);
            use_counts.clear();
            for (const auto& track : view.project->tracks)
                for (const auto& clip : track.clips) ++use_counts[clip.source];
            indexed = view.project;
        }
        selection.reconcile(*view.project);
        if (changed) changed();
    }
    std::size_t uses(SourceId id) const {
        const auto count = use_counts.find(id);
        return count == use_counts.end() ? 0 : count->second;
    }
    const TempoIndex& elapsed() const { return *elapsed_index; }
    const MeterIndex& meter() const { return *meter_index; }

    const DeviceCatalog& devices;
    Snapshot view{};
    Selection selection;
    std::filesystem::path path;
    std::uint64_t generation{};
    std::function<void()> changed;

private:
    std::unique_ptr<Session> session;
    std::shared_ptr<const Project> saved;
    std::shared_ptr<ProjectStorage> storage;
    std::shared_ptr<const Project> indexed;
    std::map<SourceId, std::size_t> use_counts;
    std::optional<TempoIndex> elapsed_index;
    std::optional<MeterIndex> meter_index;
    bool needs_migration{};
};

} // namespace kj::ui
