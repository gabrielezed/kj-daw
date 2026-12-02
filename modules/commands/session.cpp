#include <kj/session.hpp>

#include <algorithm>
#include <limits>
#include <set>
#include <utility>

namespace kj {
namespace {

template<class Entity, class Key>
auto find(std::vector<Entity>& entities, Key id) {
    return std::ranges::find(entities, id, &Entity::id);
}

template<class Entity, class Key>
Entity& get(std::vector<Entity>& entities, Key id) {
    const auto result = find(entities, id);
    if (result == entities.end()) throw Error(ErrorCode::missing, "Entity does not exist");
    return *result;
}

template<class Parent, class Key, class Children>
auto& owner(std::vector<Parent>& parents, Key id, Children children) {
    for (auto& parent : parents) {
        auto& candidates = parent.*children;
        if (find(candidates, id) != candidates.end()) return candidates;
    }
    throw Error(ErrorCode::missing, "Entity does not exist");
}

auto& notes(Project& project, NoteId id) {
    for (auto& track : project.tracks) {
        for (auto& clip : track.clips) {
            if (find(clip.notes, id) != clip.notes.end()) return clip.notes;
        }
    }
    throw Error(ErrorCode::missing, "Note does not exist");
}

template<class Entity, class Key>
void erase(std::vector<Entity>& entities, Key id) {
    const auto result = find(entities, id);
    if (result == entities.end()) throw Error(ErrorCode::missing, "Entity does not exist");
    entities.erase(result);
}

std::vector<std::size_t> note_indices(const MidiClip& clip, const std::vector<NoteId>& ids) {
    if (clip.length.value <= 0 || clip.length.value > max_tick)
        throw Error(ErrorCode::invalid, "Invalid clip length");
    if (ids.empty() || ids.size() > max_batch)
        throw Error(ErrorCode::limit, "Select between 1 and 1024 notes");
    std::set<NoteId> expected(ids.begin(), ids.end());
    if (expected.size() != ids.size()) throw Error(ErrorCode::invalid, "Duplicate note ID");
    std::vector<std::size_t> selected;
    for (std::size_t i = 0; i < clip.notes.size(); ++i)
        if (expected.erase(clip.notes[i].id) != 0) selected.push_back(i);
    if (!expected.empty()) throw Error(ErrorCode::missing, "Note does not belong to the requested clip");
    return selected;
}

struct Apply {
    Project& project;
    std::vector<std::uint64_t>& created;
    std::size_t creation_limit;

    std::uint64_t allocate() {
        if (created.size() >= creation_limit) throw Error(ErrorCode::limit, "Transaction creation limit exceeded");
        if (project.next_id > max_entity_id) throw Error(ErrorCode::limit, "Entity ID space exhausted");
        const auto id = project.next_id++;
        created.push_back(id);
        return id;
    }

    auto& clips(ClipId id) { return owner(project.tracks, id, &Track::clips); }
    void operator()(const SetTempo& cmd) { project.milli_bpm = cmd.milli_bpm; }
    void operator()(const AddTrack& cmd) { project.tracks.push_back({{allocate()}, cmd.name, {}}); }
    void operator()(const RenameTrack& cmd) { get(project.tracks, cmd.track).name = cmd.name; }
    void operator()(const RemoveTrack& cmd) { erase(project.tracks, cmd.track); }
    void operator()(const AddClip& cmd) {
        get(project.tracks, cmd.track).clips.push_back({{allocate()}, cmd.name, cmd.start, cmd.length, {}});
    }
    void operator()(const MoveClip& cmd) {
        auto& current = clips(cmd.clip);
        auto& target = get(project.tracks, cmd.track).clips;
        auto& clip = get(current, cmd.clip);
        clip.start = cmd.start;
        if (&current != &target) {
            target.push_back(std::move(clip));
            erase(current, cmd.clip);
        }
    }
    void operator()(const RenameClip& cmd) { get(clips(cmd.clip), cmd.clip).name = cmd.name; }
    void operator()(const ResizeClip& cmd) { get(clips(cmd.clip), cmd.clip).length = cmd.length; }
    void operator()(const DuplicateClip& cmd) {
        auto copy = get(clips(cmd.clip), cmd.clip);
        copy.id = {allocate()};
        copy.start = cmd.start;
        for (auto& note : copy.notes) note.id = {allocate()};
        get(project.tracks, cmd.track).clips.push_back(std::move(copy));
    }
    void operator()(const RemoveClip& cmd) { erase(clips(cmd.clip), cmd.clip); }
    void operator()(const AddNote& cmd) {
        get(clips(cmd.clip), cmd.clip).notes.push_back({{allocate()}, cmd.note});
    }
    void operator()(const MoveNotes& cmd) {
        auto& clip = get(clips(cmd.clip), cmd.clip);
        if (cmd.offset.value < -max_tick || cmd.offset.value > max_tick ||
            cmd.semitones < -127 || cmd.semitones > 127)
            throw Error(ErrorCode::invalid, "Note movement is out of range");
        for (auto index : note_indices(clip, cmd.notes)) {
            auto& data = clip.notes[index].data;
            if (data.pitch > 127) throw Error(ErrorCode::invalid, "Move requires a valid starting pitch");
            const auto pitch = static_cast<int>(data.pitch) + cmd.semitones;
            if (pitch < 0 || pitch > 127) throw Error(ErrorCode::invalid, "Move would exceed MIDI pitch range");
            data.pitch = static_cast<unsigned>(pitch);
            if (data.start.value < 0 || data.start.value > max_tick)
                throw Error(ErrorCode::invalid, "Move requires a valid starting tick");
            data.start.value += cmd.offset.value;
        }
    }

    void operator()(const QuantizeNotes& cmd) {
        auto& clip = get(clips(cmd.clip), cmd.clip);
        const auto step = cmd.step.value;
        if (step <= 0 || step > max_tick) throw Error(ErrorCode::invalid, "Invalid quantization grid");
        for (auto index : note_indices(clip, cmd.notes)) {
            auto& data = clip.notes[index].data;
            if (data.duration.value <= 0 || data.duration.value > clip.length.value ||
                data.start.value < 0 || data.start.value > clip.length.value - data.duration.value)
                throw Error(ErrorCode::invalid, "Quantize requires notes that fit in the clip");
            const auto nearest = (data.start.value + step / 2) / step;
            const auto last = (clip.length.value - data.duration.value) / step;
            data.start.value = std::min(nearest, last) * step;
        }
    }

    void operator()(const DuplicateNotes& cmd) {
        auto& clip = get(clips(cmd.clip), cmd.clip);
        const auto indices = note_indices(clip, cmd.notes);
        auto first = clip.length.value;
        std::int64_t last = 0;
        for (auto index : indices) {
            const auto& data = clip.notes[index].data;
            if (data.duration.value <= 0 || data.duration.value > clip.length.value ||
                data.start.value < 0 || data.start.value > clip.length.value - data.duration.value)
                throw Error(ErrorCode::invalid, "Duplicate requires notes that fit in the clip");
            first = std::min(first, data.start.value);
            last = std::max(last, data.start.value + data.duration.value);
        }
        for (auto index : indices) {
            auto data = clip.notes[index].data;
            data.start.value += last - first;
            if (data.start.value > clip.length.value - data.duration.value)
                throw Error(ErrorCode::invalid, "Duplicated notes would not fit in the clip");
            clip.notes.push_back({{allocate()}, data});
        }
    }

    void operator()(const EditNote& cmd) { get(notes(project, cmd.note), cmd.note).data = cmd.replacement; }
    void operator()(const RemoveNote& cmd) { erase(notes(project, cmd.note), cmd.note); }
};

using History = std::deque<std::shared_ptr<const Project>>;
void remember(History& history, const std::shared_ptr<const Project>& project) {
    history.push_back(project);
    if (history.size() > history_capacity) history.pop_front();
}

} // namespace

Session::Session(Project project) {
    validate(project);
    state_ = {0, std::make_shared<const Project>(std::move(project))};
}

Snapshot Session::snapshot() const {
    const std::scoped_lock lock(mutex_);
    return state_;
}

bool Session::can_undo() const {
    const std::scoped_lock lock(mutex_);
    return !undo_.empty();
}

bool Session::can_redo() const {
    const std::scoped_lock lock(mutex_);
    return !redo_.empty();
}

void Session::check_base(Revision base) const {
    if (base != state_.revision) throw Error(ErrorCode::conflict, "Working revision changed");
    if (base == std::numeric_limits<Revision>::max()) throw Error(ErrorCode::limit, "Revision space exhausted");
}

EditResult Session::prepare(std::span<const Command> commands, std::size_t creation_limit) const {
    if (commands.empty() || commands.size() > max_batch) throw Error(ErrorCode::limit, "Invalid batch size");
    auto candidate = std::make_shared<Project>(*state_.project);
    std::vector<std::uint64_t> created;
    for (const auto& command : commands) std::visit(Apply{*candidate, created, creation_limit}, command);
    validate(*candidate);
    if (*candidate == *state_.project) return {state_, {}};
    return {{state_.revision + 1, std::move(candidate)}, std::move(created)};
}

EditResult Session::preview(Revision base, std::span<const Command> commands, std::size_t creation_limit) const {
    const std::scoped_lock lock(mutex_);
    check_base(base);
    return prepare(commands, creation_limit);
}

EditResult Session::commit(Revision base, std::span<const Command> commands, std::size_t creation_limit) {
    const std::scoped_lock lock(mutex_);
    check_base(base);
    auto result = prepare(commands, creation_limit);
    if (result.state.revision == state_.revision) return result;
    remember(undo_, state_.project);
    redo_.clear();
    state_ = result.state;
    return result;
}

Snapshot Session::restore(Revision base, History& source, History& destination) {
    check_base(base);
    if (source.empty()) throw Error(ErrorCode::history, "No history entry available");
    auto candidate = std::make_shared<Project>(*source.back());
    candidate->next_id = state_.project->next_id;
    remember(destination, state_.project);
    source.pop_back();
    state_ = {state_.revision + 1, std::move(candidate)};
    return state_;
}

Snapshot Session::undo(Revision base) {
    const std::scoped_lock lock(mutex_);
    return restore(base, undo_, redo_);
}

Snapshot Session::redo(Revision base) {
    const std::scoped_lock lock(mutex_);
    return restore(base, redo_, undo_);
}

} // namespace kj
