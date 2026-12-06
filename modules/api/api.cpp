#include <kj/api.hpp>
#include <kj/records.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <type_traits>

namespace kj {
namespace {

template<class Id>
Id entity(Record& record) {
    return {record.integer<std::uint64_t>()};
}

Tick tick(Record& record) { return {record.integer<std::int64_t>()}; }

bool flag(Record& record) {
    const auto value = record.integer<unsigned>();
    if (value > 1) throw Error(ErrorCode::format, "Expected 0 or 1");
    return value == 1;
}

NoteData note(Record& record) {
    return {tick(record), tick(record), record.integer<unsigned>(), record.integer<unsigned>()};
}

std::vector<NoteId> note_ids(Record& record) {
    auto token = record.word();
    std::string_view remaining(token);
    std::vector<NoteId> ids;
    for (;;) {
        const auto delimiter = remaining.find(',');
        const auto value = remaining.substr(0, delimiter);
        std::uint64_t id{};
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), id);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
            id == 0 || id > max_entity_id)
            throw Error(ErrorCode::format, "Expected comma-separated positive note IDs");
        ids.push_back({id});
        if (ids.size() > max_batch) throw Error(ErrorCode::limit, "Too many note IDs");
        if (delimiter == std::string_view::npos) break;
        remaining.remove_prefix(delimiter + 1);
    }
    return ids;
}

struct Operation {
    std::string_view name;
    std::string_view input;
    Command (*parse)(Record&);
    std::size_t kind;
};

template<class T, std::size_t... I>
consteval std::size_t command_index(std::index_sequence<I...>) {
    static_assert((std::size_t{0} + ... + std::is_same_v<T, std::variant_alternative_t<I, Command>>) == 1);
    return (std::size_t{0} + ... + (std::is_same_v<T, std::variant_alternative_t<I, Command>> ? I : 0));
}

template<auto Parser>
consteval Operation operation(std::string_view name, std::string_view input) {
    using T = std::invoke_result_t<decltype(Parser), Record&>;
    return {name, input, [](Record& record) -> Command { return Parser(record); },
            command_index<T>(std::make_index_sequence<std::variant_size_v<Command>>{})};
}

constexpr std::array operations{
    operation<[](Record& r) { return SetTempo{r.integer<unsigned>()}; }>("project.set-tempo", "milliBpm:u32"),
    operation<[](Record& r) { return AddTempoPoint{tick(r), r.integer<unsigned>()}; }>("tempo.add-point", "start:tick milliBpm:u32"),
    operation<[](Record& r) { return EditTempoPoint{entity<TempoPointId>(r), r.integer<unsigned>()}; }>(
        "tempo.edit-point", "point:tempoPointId milliBpm:u32"),
    operation<[](Record& r) { return MoveTempoPoint{entity<TempoPointId>(r), tick(r)}; }>("tempo.move-point", "point:tempoPointId start:tick"),
    operation<[](Record& r) { return RemoveTempoPoint{entity<TempoPointId>(r)}; }>("tempo.remove-point", "point:tempoPointId"),
    operation<[](Record& r) { return AddMeterPoint{tick(r), {r.integer<unsigned>(), r.integer<unsigned>()}}; }>(
        "meter.add-point", "start:tick numerator:u32 denominator:u32"),
    operation<[](Record& r) { return EditMeterPoint{entity<MeterPointId>(r), {r.integer<unsigned>(), r.integer<unsigned>()}}; }>(
        "meter.edit-point", "point:meterPointId numerator:u32 denominator:u32"),
    operation<[](Record& r) { return MoveMeterPoint{entity<MeterPointId>(r), tick(r)}; }>("meter.move-point", "point:meterPointId start:tick"),
    operation<[](Record& r) { return RemoveMeterPoint{entity<MeterPointId>(r)}; }>("meter.remove-point", "point:meterPointId"),
    operation<[](Record& r) { return AddTrack{r.name()}; }>("tracks.add", "name:string"),
    operation<[](Record& r) { return RenameTrack{entity<TrackId>(r), r.name()}; }>("tracks.rename", "track:trackId name:string"),
    operation<[](Record& r) { return RemoveTrack{entity<TrackId>(r)}; }>("tracks.remove", "track:trackId"),
    operation<[](Record& r) { return AddClip{entity<TrackId>(r), r.name(), tick(r), tick(r)}; }>("clips.add", "track:trackId name:string start:tick length:tick"),
    operation<[](Record& r) { return MoveClip{entity<ClipId>(r), entity<TrackId>(r), tick(r)}; }>("clips.move", "clip:clipId track:trackId start:tick"),
    operation<[](Record& r) { return RemoveClip{entity<ClipId>(r)}; }>("clips.remove", "clip:clipId"),
    operation<[](Record& r) { return AddNote{entity<ClipId>(r), note(r)}; }>("midi.add-note", "clip:clipId start:tick duration:tick pitch:u32 velocity:u32"),
    operation<[](Record& r) { return EditNote{entity<NoteId>(r), note(r)}; }>("midi.edit-note", "note:noteId start:tick duration:tick pitch:u32 velocity:u32"),
    operation<[](Record& r) { return RemoveNote{entity<NoteId>(r)}; }>("midi.remove-note", "note:noteId"),
    operation<[](Record& r) { return RenameClip{entity<ClipId>(r), r.name()}; }>("clips.rename", "clip:clipId name:string"),
    operation<[](Record& r) { return ResizeClip{entity<ClipId>(r), tick(r)}; }>("clips.resize", "clip:clipId length:tick"),
    operation<[](Record& r) { return DuplicateClip{entity<ClipId>(r), entity<TrackId>(r), tick(r)}; }>("clips.duplicate", "clip:clipId track:trackId start:tick"),
    operation<[](Record& r) { return MoveNotes{entity<ClipId>(r), tick(r), r.integer<int>(), note_ids(r)}; }>(
        "midi.move-notes", "clip:clipId offset:tick semitones:i32 notes:noteIds"),
    operation<[](Record& r) { return QuantizeNotes{entity<ClipId>(r), tick(r), note_ids(r)}; }>(
        "midi.quantize-notes", "clip:clipId step:tick notes:noteIds"),
    operation<[](Record& r) { return DuplicateNotes{entity<ClipId>(r), note_ids(r)}; }>(
        "midi.duplicate-notes", "clip:clipId notes:noteIds"),
    operation<[](Record& r) { return AddSource{r.name(), tick(r)}; }>("sources.add", "name:string length:tick"),
    operation<[](Record& r) { return RenameSource{entity<SourceId>(r), r.name()}; }>("sources.rename", "source:sourceId name:string"),
    operation<[](Record& r) { return ResizeSource{entity<SourceId>(r), tick(r)}; }>("sources.resize", "source:sourceId length:tick"),
    operation<[](Record& r) { return DuplicateSource{entity<SourceId>(r), r.name()}; }>("sources.duplicate", "source:sourceId name:string"),
    operation<[](Record& r) { return RemoveSource{entity<SourceId>(r)}; }>("sources.remove", "source:sourceId"),
    operation<[](Record& r) { return PlaceSource{entity<SourceId>(r), entity<TrackId>(r), r.name(), tick(r)}; }>(
        "clips.place-source", "source:sourceId track:trackId name:string start:tick"),
    operation<[](Record& r) { return DuplicateLinked{entity<ClipId>(r), entity<TrackId>(r), tick(r)}; }>(
        "clips.duplicate-linked", "clip:clipId track:trackId start:tick"),
    operation<[](Record& r) { return MakeUnique{entity<ClipId>(r)}; }>("clips.make-unique", "clip:clipId"),
    operation<[](Record& r) { return RebindClip{entity<ClipId>(r), entity<SourceId>(r)}; }>("clips.rebind-source", "clip:clipId source:sourceId"),
    operation<[](Record& r) { return AddSourceNote{entity<SourceId>(r), note(r)}; }>(
        "sources.add-note", "source:sourceId start:tick duration:tick pitch:u32 velocity:u32"),
    operation<[](Record& r) { return MoveSourceNotes{entity<SourceId>(r), tick(r), r.integer<int>(), note_ids(r)}; }>(
        "sources.move-notes", "source:sourceId offset:tick semitones:i32 notes:noteIds"),
    operation<[](Record& r) { return QuantizeSourceNotes{entity<SourceId>(r), tick(r), note_ids(r)}; }>(
        "sources.quantize-notes", "source:sourceId step:tick notes:noteIds"),
    operation<[](Record& r) { return DuplicateSourceNotes{entity<SourceId>(r), note_ids(r)}; }>(
        "sources.duplicate-notes", "source:sourceId notes:noteIds"),
    operation<[](Record& r) { return SetTrackInstrument{entity<TrackId>(r), static_cast<InstrumentType>(r.integer<unsigned>())}; }>(
        "tracks.set-instrument", "track:trackId instrument:u32"),
    operation<[](Record& r) { return SetSynthParameter{entity<TrackId>(r), static_cast<SynthParameter>(r.integer<unsigned>()),
            r.integer<int>()}; }>("instruments.set-parameter", "track:trackId parameter:u32 value:i32"),
    operation<[](Record& r) { return SetTrackGain{entity<TrackId>(r), r.integer<int>()}; }>(
        "tracks.set-gain", "track:trackId gain:i32"),
    operation<[](Record& r) { return SetTrackPan{entity<TrackId>(r), r.integer<int>()}; }>(
        "tracks.set-pan", "track:trackId pan:i32"),
    operation<[](Record& r) { return SetTrackMute{entity<TrackId>(r), flag(r)}; }>(
        "tracks.set-mute", "track:trackId mute:u32"),
    operation<[](Record& r) { return SetTrackSolo{entity<TrackId>(r), flag(r)}; }>(
        "tracks.set-solo", "track:trackId solo:u32"),
    operation<[](Record& r) { return SetMasterGain{r.integer<int>()}; }>("master.set-gain", "gain:i32"),
};
static_assert([] {
    if (operations.size() != std::variant_size_v<Command>) return false;
    for (std::size_t i = 0; i < operations.size(); ++i)
        for (std::size_t j = i + 1; j < operations.size(); ++j)
            if (operations[i].name == operations[j].name || operations[i].kind == operations[j].kind) return false;
    return true;
}());

void write_fields(std::ostream& out, std::string_view input, std::string_view operation_name) {
    out << '[';
    bool first = true;
    while (!input.empty()) {
        const auto end = input.find(' ');
        const auto field = input.substr(0, end);
        const auto colon = field.find(':');
        const auto key = field.substr(0, colon);
        const auto type = field.substr(colon + 1);
        if (!first) out << ',';
        first = false;
        out << "{\"name\":\"" << key << "\",\"type\":\"" << type << "\",\"required\":true";
        if (type == "tick") {
            const auto unit = key != "start" ? "tick" : operation_name == "sources.add-note" ? "source-tick" :
                              operation_name.starts_with("midi.") ? "clip-tick" : "project-tick";
            out << ",\"unit\":\"" << unit << "\",\"minimum\":" << (key == "offset" ? -max_tick : key == "start" ? 0 : 1)
                << ",\"maximum\":" << max_tick;
        } else if (key == "pitch" || key == "velocity" || key == "semitones") {
            out << ",\"unit\":\"" << (key == "velocity" ? "midi-velocity" : "semitone")
                << "\",\"minimum\":" << (key == "velocity" ? 1 : key == "semitones" ? -127 : 0) << ",\"maximum\":127";
        } else if (key == "milliBpm") {
            out << ",\"unit\":\"milli-BPM\",\"minimum\":" << min_tempo << ",\"maximum\":" << max_tempo;
        } else if (key == "numerator" || key == "denominator") {
            out << ",\"minimum\":1,\"maximum\":32";
        } else if (type == "noteIds") {
            out << ",\"encoding\":\"comma-separated IDs\",\"minItems\":1,\"maxItems\":" << max_batch;
        } else if (type == "string") {
            out << ",\"maxUtf8Bytes\":160";
        } else if (key == "instrument") {
            out << ",\"minimum\":0,\"maximum\":1";
        } else if (key == "parameter") {
            out << ",\"minimum\":0,\"maximum\":" << std::size(synth_parameters) - 1;
        } else if (key == "value") {
            out << ",\"minimum\":0,\"maximum\":2000";
        } else if (key == "gain") {
            out << ",\"unit\":\"centi-dB\",\"minimum\":" << silent_gain << ",\"maximum\":" << max_gain
                << ",\"default\":0,\"silenceValue\":" << silent_gain;
        } else if (key == "pan") {
            out << ",\"unit\":\"permille\",\"minimum\":" << -pan_limit << ",\"maximum\":" << pan_limit << ",\"default\":0";
        } else if (key == "mute" || key == "solo") {
            out << ",\"minimum\":0,\"maximum\":1,\"default\":0";
        } else {
            out << ",\"minimum\":1,\"maximum\":" << max_entity_id;
        }
        out << '}';
        if (end == std::string_view::npos) break;
        input.remove_prefix(end + 1);
    }
    out << ']';
}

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

void write_discovery(std::ostream& stream, bool timing, bool production) {
    stream << "{\"apiVersion\":" << api_version << ",\"ticksPerQuarter\":" << ticks_per_quarter
           << ",\"maxBatch\":" << max_batch << ",\"maxRecordBytes\":" << max_record_bytes << ",\"commands\":[\n";
    bool first = true;
    for (const auto& op : operations) {
        if (!timing && (op.name.starts_with("tempo.") || op.name.starts_with("meter."))) continue;
        if (!production && op.kind >= command_index<SetTrackInstrument>(
            std::make_index_sequence<std::variant_size_v<Command>>{})) continue;
        if (!first) stream << ",\n";
        first = false;
        stream << "  {\"name\":\"" << op.name << "\",\"input\":\"" << op.input
               << "\",\"permission\":\"project.write\",\"fields\":";
        write_fields(stream, op.input, op.name);
        stream << ",\"output\":\"snapshot and created IDs\",\"history\":\"one step per changed batch\""
                  ",\"errors\":[\"format\",\"missing\",\"invalid\",\"limit\",\"conflict\"]}";
    }
    stream << "\n]";
    if (production) {
        stream << ",\"instrumentTypes\":";
        write_instrument_types(stream);
    }
    stream << ",\"queries\":[\"project.snapshot\"],"
              "\"transactions\":[\"preview\",\"commit\",\"undo\",\"redo\"],"
              "\"access\":{\"liveSession\":false,\"scripting\":false,\"mcp\":false,"
                  "\"headless\":[\"new\",\"inspect\",\"validate\",\"preview\",\"apply\",\"render\",\"recover\",\"migrate\"],"
              "\"history\":\"in-process\"}}\n";
}

void write_instrument_types(std::ostream& stream) {
    stream << "[{\"id\":0,\"name\":\"reference-sine\",\"parameters\":[]},"
              "{\"id\":1,\"name\":\"poly-synth\",\"parameters\":[";
    bool first = true;
    for (const auto& parameter : synth_parameters) {
        if (!first) stream << ',';
        first = false;
        stream << "{\"id\":" << static_cast<unsigned>(parameter.id) << ",\"name\":\"" << parameter.name
               << "\",\"type\":\"integer\",\"unit\":\"" << parameter.unit << "\",\"minimum\":" << parameter.minimum
               << ",\"maximum\":" << parameter.maximum << ",\"default\":" << parameter.initial;
        if (parameter.id == SynthParameter::waveform)
            stream << ",\"choices\":[\"sine\",\"triangle\",\"saw\",\"square\"]";
        stream << '}';
    }
    stream << "]}]";
}

} // namespace kj
