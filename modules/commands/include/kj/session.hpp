#pragma once

#include <kj/project.hpp>

#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <variant>

namespace kj {

struct SetTempo { unsigned milli_bpm; };
struct AddTrack { std::string name; };
struct RenameTrack { TrackId track; std::string name; };
struct RemoveTrack { TrackId track; };
struct AddClip { TrackId track; std::string name; Tick start; Tick length; };
struct MoveClip { ClipId clip; TrackId track; Tick start; };
struct RemoveClip { ClipId clip; };
struct RenameClip { ClipId clip; std::string name; };
struct ResizeClip { ClipId clip; Tick length; };
struct DuplicateClip { ClipId clip; TrackId track; Tick start; };
struct AddNote { ClipId clip; NoteData note; };
struct EditNote { NoteId note; NoteData replacement; };
struct RemoveNote { NoteId note; };
struct MoveNotes { ClipId clip; Tick offset; int semitones; std::vector<NoteId> notes; };
struct QuantizeNotes { ClipId clip; Tick step; std::vector<NoteId> notes; };
struct DuplicateNotes { ClipId clip; std::vector<NoteId> notes; };

using Command = std::variant<SetTempo, AddTrack, RenameTrack, RemoveTrack, AddClip, MoveClip,
                             RemoveClip, AddNote, EditNote, RemoveNote, RenameClip, ResizeClip, DuplicateClip,
                             MoveNotes, QuantizeNotes, DuplicateNotes>;
using Revision = std::uint64_t;

inline constexpr std::size_t max_batch = 1024;
inline constexpr std::size_t history_capacity = 32;

struct Snapshot {
    Revision revision;
    std::shared_ptr<const Project> project;
};

struct EditResult {
    Snapshot state;
    std::vector<std::uint64_t> created;
};

class Session {
public:
    explicit Session(Project project);
    Snapshot snapshot() const;
    bool can_undo() const;
    bool can_redo() const;
    EditResult preview(Revision base, std::span<const Command> commands,
                       std::size_t creation_limit = std::numeric_limits<std::size_t>::max()) const;
    EditResult commit(Revision base, std::span<const Command> commands,
                      std::size_t creation_limit = std::numeric_limits<std::size_t>::max());
    Snapshot undo(Revision base);
    Snapshot redo(Revision base);

private:
    void check_base(Revision base) const;
    EditResult prepare(std::span<const Command> commands, std::size_t creation_limit) const;
    Snapshot restore(Revision base, std::deque<std::shared_ptr<const Project>>& source,
                     std::deque<std::shared_ptr<const Project>>& destination);

    mutable std::mutex mutex_;
    Snapshot state_;
    std::deque<std::shared_ptr<const Project>> undo_;
    std::deque<std::shared_ptr<const Project>> redo_;
};

} // namespace kj
