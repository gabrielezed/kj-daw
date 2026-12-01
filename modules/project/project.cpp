#include <kj/project.hpp>

#include <unordered_set>

namespace kj {
namespace {

void require(bool valid, const char* message) {
    if (!valid) throw Error(ErrorCode::invalid, message);
}

bool valid_range(Tick start, Tick length, std::int64_t end) {
    return start.value >= 0 && start.value < end && length.value > 0 &&
           length.value <= end - start.value;
}

} // namespace

void validate(const Project& project) {
    require(valid_name(project.name), "Invalid project name");
    require(project.milli_bpm >= min_tempo && project.milli_bpm <= max_tempo, "Tempo out of range");
    require(project.next_id > 0 && project.next_id <= max_entity_id + 1, "Invalid next entity ID");
    std::unordered_set<std::uint64_t> ids;
    const auto check_id = [&](auto id) {
        if (ids.size() == max_entities) throw Error(ErrorCode::limit, "Project entity limit exceeded");
        require(id.value > 0 && id.value < project.next_id, "Entity ID outside allocator range");
        require(ids.insert(id.value).second, "Duplicate entity ID");
    };
    for (const auto& track : project.tracks) {
        check_id(track.id);
        require(valid_name(track.name), "Invalid track name");
        for (const auto& clip : track.clips) {
            check_id(clip.id);
            require(valid_name(clip.name), "Invalid clip name");
            require(valid_range(clip.start, clip.length, max_tick), "Invalid clip range");
            for (const auto& note : clip.notes) {
                check_id(note.id);
                require(valid_range(note.data.start, note.data.duration, clip.length.value),
                        "Note must fit in its clip");
                require(note.data.pitch <= 127 && note.data.velocity > 0 &&
                        note.data.velocity <= 127, "Invalid MIDI pitch or velocity");
            }
        }
    }
}

} // namespace kj
