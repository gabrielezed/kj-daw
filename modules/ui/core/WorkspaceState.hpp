#pragma once

#include <kj/persistence.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <set>

namespace kj::ui {

struct ClipView {
    const Track* track{};
    const MidiClip* clip{};
};

inline ClipView locate(const Project& project, ClipId id) {
    for (const auto& track : project.tracks) {
        const auto found = std::ranges::find(track.clips, id, &MidiClip::id);
        if (found != track.clips.end()) return {&track, &*found};
    }
    return {};
}

struct Selection {
    TrackId track;
    ClipId clip;
    std::set<ClipId> clips;
    std::set<NoteId> notes;
    bool piano{};

    void choose(TrackId trackId, ClipId clipId, bool toggle) {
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
    void reconcile(const Project& project) {
        std::erase_if(clips, [&](ClipId id) { return !locate(project, id).clip; });
        if (!locate(project, clip).clip) clip = clips.empty() ? ClipId{} : *clips.begin();
        const auto found = locate(project, clip);
        if (found.track) track = found.track->id;
        else if (std::ranges::find(project.tracks, track, &Track::id) == project.tracks.end()) track = {};
        if (found.clip) {
            std::erase_if(notes, [&](NoteId id) {
                return std::ranges::find(found.clip->notes, id, &Note::id) == found.clip->notes.end();
            });
        } else {
            notes.clear();
        }
    }
};

class WorkspaceState {
public:
    WorkspaceState() { replace(Project{"Untitled", 120'000, 1, {}}); }

    void replace(Project project, std::filesystem::path destination = {},
                 std::shared_ptr<ProjectStorage> owner = {}) {
        auto updated = std::make_unique<Session>(std::move(project));
        auto initial = updated->snapshot();
        session = std::move(updated);
        ++generation;
        view = initial;
        saved = initial.project;
        path = std::move(destination);
        storage = std::move(owner);
        selection = {};
        publish();
    }

    bool dirty() const {
        const auto& a = *saved;
        const auto& b = *view.project;
        return saved != view.project && (a.name != b.name || a.milli_bpm != b.milli_bpm || a.tracks != b.tracks);
    }
    bool refers_to(const std::filesystem::path& destination) const {
        if (path.empty()) return false;
        std::error_code error;
        return path == destination || std::filesystem::equivalent(path, destination, error);
    }
    bool read_only() const { return !path.empty() && !storage; }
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
    }
    std::shared_ptr<ProjectStorage> writer() const { return storage; }
    std::vector<std::uint64_t> commit(std::span<const Command> commands, Revision base,
                                     std::size_t creation_limit = std::numeric_limits<std::size_t>::max()) {
        if (commands.empty()) return {};
        auto result = session->commit(base, commands, creation_limit);
        if (result.state.revision != view.revision) {
            view = std::move(result.state);
            publish();
        }
        return std::move(result.created);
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
        selection.reconcile(*view.project);
        if (changed) changed();
    }

    Snapshot view{};
    Selection selection;
    std::filesystem::path path;
    std::uint64_t generation{};
    std::function<void()> changed;

private:
    std::unique_ptr<Session> session;
    std::shared_ptr<const Project> saved;
    std::shared_ptr<ProjectStorage> storage;
};

} // namespace kj::ui
