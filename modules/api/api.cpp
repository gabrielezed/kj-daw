#include <kj/api.hpp>
#include <kj/records.hpp>

#include <algorithm>
#include <array>

namespace kj {
namespace {

template<class Id>
Id entity(Record& record) {
    return {record.integer<std::uint64_t>()};
}

Tick tick(Record& record) { return {record.integer<std::int64_t>()}; }

NoteData note(Record& record) {
    return {tick(record), tick(record), record.integer<unsigned>(), record.integer<unsigned>()};
}

struct Operation {
    std::string_view name;
    std::string_view input;
    Command (*parse)(Record&);
};

constexpr std::array operations{
    Operation{"project.set-tempo", "milliBpm:u32", [](Record& r) -> Command {
        return SetTempo{r.integer<unsigned>()};
    }},
    Operation{"tracks.add", "name:string", [](Record& r) -> Command {
        return AddTrack{r.name()};
    }},
    Operation{"tracks.rename", "track:trackId name:string", [](Record& r) -> Command {
        return RenameTrack{entity<TrackId>(r), r.name()};
    }},
    Operation{"tracks.remove", "track:trackId", [](Record& r) -> Command {
        return RemoveTrack{entity<TrackId>(r)};
    }},
    Operation{"clips.add", "track:trackId name:string start:tick length:tick", [](Record& r) -> Command {
        return AddClip{entity<TrackId>(r), r.name(), tick(r), tick(r)};
    }},
    Operation{"clips.move", "clip:clipId track:trackId start:tick", [](Record& r) -> Command {
        return MoveClip{entity<ClipId>(r), entity<TrackId>(r), tick(r)};
    }},
    Operation{"clips.remove", "clip:clipId", [](Record& r) -> Command {
        return RemoveClip{entity<ClipId>(r)};
    }},
    Operation{"midi.add-note", "clip:clipId start:tick duration:tick pitch:u32 velocity:u32", [](Record& r) -> Command {
        return AddNote{entity<ClipId>(r), note(r)};
    }},
    Operation{"midi.edit-note", "note:noteId start:tick duration:tick pitch:u32 velocity:u32", [](Record& r) -> Command {
        return EditNote{entity<NoteId>(r), note(r)};
    }},
    Operation{"midi.remove-note", "note:noteId", [](Record& r) -> Command {
        return RemoveNote{entity<NoteId>(r)};
    }},
    Operation{"clips.rename", "clip:clipId name:string", [](Record& r) -> Command {
        return RenameClip{entity<ClipId>(r), r.name()};
    }},
    Operation{"clips.resize", "clip:clipId length:tick", [](Record& r) -> Command {
        return ResizeClip{entity<ClipId>(r), tick(r)};
    }},
    Operation{"clips.duplicate", "clip:clipId track:trackId start:tick", [](Record& r) -> Command {
        return DuplicateClip{entity<ClipId>(r), entity<TrackId>(r), tick(r)};
    }},
};
static_assert(operations.size() == std::variant_size_v<Command>);

} // namespace

std::vector<Command> read_batch(std::istream& stream) {
    std::string line;
    if (!read_record(stream, line)) throw Error(ErrorCode::format, "Missing batch signature");
    Record header(line);
    if (header.word() != "KJ-EDIT") throw Error(ErrorCode::format, "Unknown batch signature");
    if (header.integer<unsigned>() != api_version) throw Error(ErrorCode::version, "Unsupported API version");
    header.end();

    std::vector<Command> commands;
    while (read_record(stream, line)) {
        if (commands.size() == max_batch) throw Error(ErrorCode::limit, "Batch command limit exceeded");
        Record record(line);
        const auto name = record.word();
        const auto op = std::ranges::find(operations, name, &Operation::name);
        if (op == operations.end()) throw Error(ErrorCode::format, "Unknown command");
        commands.push_back(op->parse(record));
        record.end();
    }
    return commands;
}

void write_discovery(std::ostream& stream) {
    stream << "{\"apiVersion\":" << api_version << ",\"ticksPerQuarter\":" << ticks_per_quarter
           << ",\"maxBatch\":" << max_batch << ",\"commands\":[\n";
    for (std::size_t index = 0; index < operations.size(); ++index) {
        const auto& op = operations[index];
        if (index != 0) stream << ",\n";
        stream << "  {\"name\":\"" << op.name << "\",\"input\":\"" << op.input
               << "\",\"permission\":\"project.write\"}";
    }
    stream << "\n],\"queries\":[\"project.snapshot\"],"
              "\"transactions\":[\"preview\",\"commit\",\"undo\",\"redo\"]}\n";
}

} // namespace kj
