#include <kj/api.hpp>
#include <kj/records.hpp>
#include "legacy_device_api.hpp"
#include "typed_input.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <type_traits>
#include <iomanip>
#include <locale>
#include <iterator>
#include <map>
#include <set>
#include <optional>
#include <utility>
#include <sstream>

namespace kj {
using namespace typed_input;
namespace {

template<class Id>
Id entity(Input& input) {
    return {input.integer<std::uint64_t>()};
}

Tick tick(Input& input) { return {input.integer<std::int64_t>()}; }

bool flag(Input& input) { return input.flag(); }

NoteData note(Input& input) {
    return {tick(input), tick(input), input.integer<unsigned>(), input.integer<unsigned>()};
}

template <typename Id>
std::vector<Id> id_list(Input& input) {
    if (!input.record()) {
        const auto [name, value] = input.next();
        std::vector<Id> ids;
        for (const auto& item : rows(name, value, 1, max_batch)) {
            const auto id = exact_integer<std::uint64_t>(item);
            if (!id || *id == 0 || *id > max_entity_id) reject_field(name, "a list of IDs", shown(item) + " at position " + std::to_string(ids.size() + 1));
            ids.push_back({*id});
        }
        return ids;
    }
    auto token = input.word();
    std::string_view remaining(token);
    std::vector<Id> ids;
    for (;;) {
        const auto delimiter = remaining.find(',');
        const auto value = remaining.substr(0, delimiter);
        std::uint64_t id{};
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), id);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
            id == 0 || id > max_entity_id)
            throw Error(ErrorCode::format, "Expected comma-separated positive IDs");
        ids.push_back({id});
        if (ids.size() > max_batch) throw Error(ErrorCode::limit, "Too many IDs");
        if (delimiter == std::string_view::npos) break;
        remaining.remove_prefix(delimiter + 1);
    }
    return ids;
}

// "all", which an empty list stands for, or IDs that may be 0. `members` and `zero` name them in an error.
template<class Id> std::vector<Id> list_or_all(Input& input, const char* members, const char* zero) {
    std::vector<Id> ids;
    const auto add = [&](std::optional<std::uint64_t> id) {
        if (!id || *id > max_entity_id) return false;
        if (ids.size() == max_batch) throw Error(ErrorCode::limit, "Too many IDs. Use all instead");
        ids.push_back(Id{*id});
        return true;
    };
    if (!input.record()) {
        const auto [name, value] = input.next();
        if (const auto* text = std::get_if<std::string>(&value.data); text && *text == "all") return ids;
        for (const auto& item : rows(name, value, 1, max_batch))
            if (!add(exact_integer<std::uint64_t>(item)))
                reject_field(name, "\"all\" or a list of " + std::string(members) + " IDs, 0 for " + zero, shown(item) + " at position " + std::to_string(ids.size() + 1));
        return ids;
    }
    const auto token = input.word();
    if (token == "all") return ids;
    for (std::string_view remaining(token);;) {
        const auto delimiter = remaining.find(',');
        const auto value = remaining.substr(0, delimiter);
        std::uint64_t id{};
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), id);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !add(id))
            throw Error(ErrorCode::format, "Expected all or comma-separated " + std::string(members) + " IDs, 0 for " + zero);
        if (delimiter == std::string_view::npos) return ids;
        remaining.remove_prefix(delimiter + 1);
    }
}
std::vector<std::uint64_t> channel_list(Input& input) { return list_or_all<std::uint64_t>(input, "channel", "the master"); }
std::vector<TrackId> row_list(Input& input) { return list_or_all<TrackId>(input, "track", "the row of patterns"); }

// Names with a space between them.
std::vector<std::string> setting_names(const std::string& text) {
    std::istringstream input(text);
    std::vector<std::string> names;
    for (std::string name; input >> name;) names.push_back(name);
    if (names.empty() || names.size() > max_batch)
        throw Error(ErrorCode::format, "Name the settings, with a space between them. variants.sound-differences lists them", {0, {}, "settings", {}, {}});
    return names;
}

std::vector<NoteId> note_ids(Input& input) { return id_list<NoteId>(input); }

// "none" (when allow_none is set) or comma-separated tick:value pairs in ascending tick order.
// A value may instead be a number with its unit, resolved against the target when the command applies.
template<class Edit> Edit automation_points(Input& input, Edit edit, bool allow_none = true) {
    auto& points = edit.points;
    if (!input.record()) {
        const auto [name, value] = input.next();
        for (const auto& row : rows(name, value, allow_none ? 0 : 1, max_automation_points)) {
            const auto index = points.size();
            const auto [at, level, curve] = row_values<3>(row, {"tick", "value", "curve"}, 2, name, index);
            int stored{};
            if (const auto* text = std::get_if<std::string>(&level->data)) {
                auto quantity = decode_quantity(*text);
                if (!quantity) reject_field(name, "a whole number or a number with its unit, such as \"200hz\"", shown(*level));
                edit.quantities.push_back({index, std::move(*quantity)});
            } else {
                stored = row_integer<int>(*level, name, "value", index);
            }
            points.push_back({{row_integer<std::int64_t>(*at, name, "tick", index)}, stored, curve ? row_integer<int>(*curve, name, "curve", index) : 0});
        }
        return edit;
    }
    const auto token = input.word();
    if (allow_none && token == "none") return edit;
    std::string_view remaining(token);
    for (;;) {
        const auto delimiter = remaining.find(',');
        const auto pair = remaining.substr(0, delimiter);
        const auto colon = pair.find(':');
        std::int64_t at{};
        int value{};
        const auto tick_text = pair.substr(0, colon);
        auto value_text = colon == std::string_view::npos ? std::string_view{} : pair.substr(colon + 1);
        int curve{};
        if (const auto bend = value_text.find('~'); bend != std::string_view::npos) {
            const auto text = value_text.substr(bend + 1);
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), curve);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                throw Error(ErrorCode::format, "Expected a curve from -100 to 100 after ~");
            value_text = value_text.substr(0, bend);
        }
        const auto a = std::from_chars(tick_text.data(), tick_text.data() + tick_text.size(), at);
        auto b = std::from_chars(value_text.data(), value_text.data() + value_text.size(), value);
        if (b.ec != std::errc{} || b.ptr != value_text.data() + value_text.size()) {
            if (auto quantity = decode_quantity(value_text)) {
                edit.quantities.push_back({points.size(), std::move(*quantity)});
                value = 0;
                b = {value_text.data() + value_text.size(), std::errc{}};
            }
        }
        if (colon == std::string_view::npos || a.ec != std::errc{} || a.ptr != tick_text.data() + tick_text.size() ||
            b.ec != std::errc{} || b.ptr != value_text.data() + value_text.size())
            throw Error(ErrorCode::format, allow_none
                ? "Expected none or comma-separated tick:value automation points"
                : "Expected comma-separated tick:value automation points");
        points.push_back({{at}, value, curve});
        if (points.size() > max_record_automation_points)
            throw Error(ErrorCode::limit, "Too many automation points in one operation");
        if (delimiter == std::string_view::npos) break;
        remaining.remove_prefix(delimiter + 1);
    }
    return edit;
}

unsigned midi_control(Input& input) {
    if (const auto control = decode_control(input.name())) return *control;
    throw Error(ErrorCode::format, "Expected pitch-bend, pressure or cc0 to cc119");
}

// A typed value, or a number with its unit that the command resolves against the parameter.
template<class Edit> Edit parameter_value(Input& input, Edit edit) {
    std::string text;
    if (input.record()) {
        text = input.name();
    } else {
        const auto [name, value] = input.next();
        if (const auto* on = std::get_if<bool>(&value.data)) {
            edit.value = *on;
            return edit;
        }
        // A bare number is in the unit of the parameter, whose kind is only known when the command applies.
        if (const auto* number = std::get_if<double>(&value.data)) edit.quantity = ParameterQuantity{*number, {}};
        else if (const auto whole = exact_integer<std::int64_t>(value)) edit.quantity = ParameterQuantity{static_cast<double>(*whole), {}};
        else if (const auto* given = std::get_if<std::string>(&value.data)) text = *given;
        else reject_field(name, "a number, true, false or text such as \"120hz\"", shown(value));
        if (edit.quantity) return edit;
    }
    if (auto quantity = decode_quantity(text)) edit.quantity = std::move(quantity);
    else edit.value = decode_parameter(text);
    return edit;
}

inline constexpr std::size_t max_record_notes = 128;

// "none" (when allow_none is set) or semicolon-separated start,duration,pitch,velocity 4-tuples.
std::vector<NoteData> note_list(Input& input, bool allow_none) {
    std::vector<NoteData> notes;
    if (!input.record()) {
        const auto [name, value] = input.next();
        const auto& items = rows(name, value, allow_none ? 0 : 1, max_bulk_notes);
        notes.reserve(items.size());
        for (const auto& row : items) {
            const auto index = notes.size();
            const auto [start, duration, pitch, velocity] = row_values<4>(row, {"start", "duration", "pitch", "velocity"}, 4, name, index);
            notes.push_back({{row_integer<std::int64_t>(*start, name, "start", index)}, {row_integer<std::int64_t>(*duration, name, "duration", index)},
                             row_integer<unsigned>(*pitch, name, "pitch", index), row_integer<unsigned>(*velocity, name, "velocity", index)});
        }
        return notes;
    }
    const auto token = input.word();
    if (token == "none") {
        if (!allow_none) throw Error(ErrorCode::invalid, "Note list must contain at least one note");
        return notes;
    }
    std::string_view remaining(token);
    std::size_t index = 0;
    const auto parse_int = [](std::string_view text, auto& out) -> bool {
        if (text.empty()) return false;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), out);
        return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
    };
    for (;;) {
        const auto semi = remaining.find(';');
        auto item = remaining.substr(0, semi);
        const auto bad = [&] {
            throw Error(ErrorCode::format, "Malformed note at index " + std::to_string(index) +
                                               ": expected start,duration,pitch,velocity");
        };
        const auto c1 = item.find(',');
        if (c1 == std::string_view::npos) bad();
        const auto c2 = item.find(',', c1 + 1);
        if (c2 == std::string_view::npos) bad();
        const auto c3 = item.find(',', c2 + 1);
        if (c3 == std::string_view::npos || item.find(',', c3 + 1) != std::string_view::npos) bad();
        std::int64_t start{}, duration{};
        unsigned pitch{}, velocity{};
        if (!parse_int(item.substr(0, c1), start) || !parse_int(item.substr(c1 + 1, c2 - c1 - 1), duration) ||
            !parse_int(item.substr(c2 + 1, c3 - c2 - 1), pitch) || !parse_int(item.substr(c3 + 1), velocity))
            bad();
        if (notes.size() == max_record_notes)
            throw Error(ErrorCode::limit, "Too many notes in one record (max 128)");
        notes.push_back({{start}, {duration}, pitch, velocity});
        ++index;
        if (semi == std::string_view::npos) break;
        remaining.remove_prefix(semi + 1);
    }
    return notes;
}

// Text of any length and lines. A record holds one line, so it writes them with escapes.
std::string long_text(Input& input) { return input.record() ? unescape_lines(input.name()) : input.name(); }

struct Operation {
    std::string_view name;
    std::string_view input;
    std::string_view creates; // The kind of entity whose ID is the main result, or empty.
    Command (*parse)(Input&);
    std::size_t kind;
};

template<class T, std::size_t... I>
consteval std::size_t command_index(std::index_sequence<I...>) {
    static_assert((std::size_t{0} + ... + std::is_same_v<T, std::variant_alternative_t<I, CommandVariant>>) == 1);
    return (std::size_t{0} + ... + (std::is_same_v<T, std::variant_alternative_t<I, CommandVariant>> ? I : 0));
}

template<auto Parser>
consteval Operation operation(std::string_view name, std::string_view input, std::string_view creates = {}) {
    using T = std::invoke_result_t<decltype(Parser), Input&>;
    return {name, input, creates, [](Input& fields) -> Command { return Parser(fields); },
            command_index<T>(std::make_index_sequence<std::variant_size_v<CommandVariant>>{})};
}

constexpr std::array operations{
    operation<[](Input& r) { return SetTempo{r.integer<unsigned>()}; }>("project.set-tempo", "milliBpm:u32"),
    operation<[](Input& r) { return AddTempoPoint{tick(r), r.integer<unsigned>()}; }>("tempo.add-point", "start:tick milliBpm:u32", "tempoPoint"),
    operation<[](Input& r) { return EditTempoPoint{entity<TempoPointId>(r), r.integer<unsigned>()}; }>(
        "tempo.edit-point", "point:tempoPointId milliBpm:u32"),
    operation<[](Input& r) { return MoveTempoPoint{entity<TempoPointId>(r), tick(r)}; }>("tempo.move-point", "point:tempoPointId start:tick"),
    operation<[](Input& r) { return RemoveTempoPoint{entity<TempoPointId>(r)}; }>("tempo.remove-point", "point:tempoPointId"),
    operation<[](Input& r) { return SetTempoRamp{entity<TempoPointId>(r), flag(r)}; }>("tempo.set-ramp", "point:tempoPointId ramp:u32"),
    operation<[](Input& r) { return AddMeterPoint{tick(r), {r.integer<unsigned>(), r.integer<unsigned>()}}; }>(
        "meter.add-point", "start:tick numerator:u32 denominator:u32", "meterPoint"),
    operation<[](Input& r) { return EditMeterPoint{entity<MeterPointId>(r), {r.integer<unsigned>(), r.integer<unsigned>()}}; }>(
        "meter.edit-point", "point:meterPointId numerator:u32 denominator:u32"),
    operation<[](Input& r) { return MoveMeterPoint{entity<MeterPointId>(r), tick(r)}; }>("meter.move-point", "point:meterPointId start:tick"),
    operation<[](Input& r) { return RemoveMeterPoint{entity<MeterPointId>(r)}; }>("meter.remove-point", "point:meterPointId"),
    operation<[](Input& r) { return AddTrack{r.name()}; }>("tracks.add", "name:string", "track"),
    operation<[](Input& r) { return RenameTrack{entity<TrackId>(r), r.name()}; }>("tracks.rename", "track:trackId name:string"),
    operation<[](Input& r) { return RemoveTrack{entity<TrackId>(r)}; }>("tracks.remove", "track:trackId"),
    operation<[](Input& r) { return AddClip{entity<TrackId>(r), r.name(), tick(r), tick(r)}; }>("clips.add", "track:trackId name:string start:tick length:tick", "clip"),
    operation<[](Input& r) { return MoveClip{entity<ClipId>(r), entity<TrackId>(r), tick(r)}; }>("clips.move", "clip:clipId track:trackId start:tick"),
    operation<[](Input& r) { return RemoveClip{entity<ClipId>(r)}; }>("clips.remove", "clip:clipId"),
    operation<[](Input& r) { return AddNote{entity<ClipId>(r), note(r)}; }>("midi.add-note", "clip:clipId start:tick duration:tick pitch:u32 velocity:u32", "note"),
    operation<[](Input& r) { return AddNotes{entity<ClipId>(r), note_list(r, false)}; }>("midi.add-notes", "clip:clipId notes:noteList", "note"),
    operation<[](Input& r) { return ReplaceClipNotes{entity<ClipId>(r), note_list(r, true)}; }>("midi.replace-notes", "clip:clipId notes:noteList", "note"),
    operation<[](Input& r) { return EditNote{entity<NoteId>(r), note(r)}; }>("midi.edit-note", "note:noteId start:tick duration:tick pitch:u32 velocity:u32"),
    operation<[](Input& r) { return RemoveNote{entity<NoteId>(r)}; }>("midi.remove-note", "note:noteId"),
    operation<[](Input& r) { return RenameClip{entity<ClipId>(r), r.name()}; }>("clips.rename", "clip:clipId name:string"),
    operation<[](Input& r) { return ResizeClip{entity<ClipId>(r), tick(r)}; }>("clips.resize", "clip:clipId length:tick"),
    operation<[](Input& r) { return DuplicateClip{entity<ClipId>(r), entity<TrackId>(r), tick(r)}; }>("clips.duplicate", "clip:clipId track:trackId start:tick", "clip"),
    operation<[](Input& r) { return MoveNotes{entity<ClipId>(r), tick(r), r.integer<int>(), note_ids(r)}; }>(
        "midi.move-notes", "clip:clipId offset:tick semitones:i32 notes:noteIds"),
    operation<[](Input& r) { return QuantizeNotes{entity<ClipId>(r), tick(r), note_ids(r)}; }>(
        "midi.quantize-notes", "clip:clipId step:tick notes:noteIds"),
    operation<[](Input& r) { return DuplicateNotes{entity<ClipId>(r), note_ids(r)}; }>(
        "midi.duplicate-notes", "clip:clipId notes:noteIds", "note"),
    operation<[](Input& r) { return AddSource{r.name(), tick(r)}; }>("sources.add", "name:string length:tick", "source"),
    operation<[](Input& r) { return RenameSource{entity<SourceId>(r), r.name()}; }>("sources.rename", "source:sourceId name:string"),
    operation<[](Input& r) { return ResizeSource{entity<SourceId>(r), tick(r)}; }>("sources.resize", "source:sourceId length:tick"),
    operation<[](Input& r) { return DuplicateSource{entity<SourceId>(r), r.name()}; }>("sources.duplicate", "source:sourceId name:string", "source"),
    operation<[](Input& r) { return RemoveSource{entity<SourceId>(r)}; }>("sources.remove", "source:sourceId"),
    operation<[](Input&) { return RemoveUnusedSources{}; }>("sources.remove-unused", ""),
    operation<[](Input& r) { return PlaceSource{entity<SourceId>(r), entity<TrackId>(r), r.name(), tick(r)}; }>(
        "clips.place-source", "source:sourceId track:trackId name:string start:tick", "clip"),
    operation<[](Input& r) { return DuplicateLinked{entity<ClipId>(r), entity<TrackId>(r), tick(r)}; }>(
        "clips.duplicate-linked", "clip:clipId track:trackId start:tick", "clip"),
    operation<[](Input& r) { return MakeUnique{entity<ClipId>(r)}; }>("clips.make-unique", "clip:clipId", "source"),
    operation<[](Input& r) { return RebindClip{entity<ClipId>(r), entity<SourceId>(r)}; }>("clips.rebind-source", "clip:clipId source:sourceId"),
    operation<[](Input& r) { return AddSourceNote{entity<SourceId>(r), note(r)}; }>(
        "sources.add-note", "source:sourceId start:tick duration:tick pitch:u32 velocity:u32", "note"),
    operation<[](Input& r) { return AddSourceNotes{entity<SourceId>(r), note_list(r, false)}; }>(
        "sources.add-notes", "source:sourceId notes:noteList", "note"),
    operation<[](Input& r) { return ReplaceSourceNotes{entity<SourceId>(r), note_list(r, true)}; }>(
        "sources.replace-notes", "source:sourceId notes:noteList", "note"),
    operation<[](Input& r) {
        return automation_points(r, SetSourceControl{entity<SourceId>(r), midi_control(r), {}});
    }>("sources.set-control", "source:sourceId control:string points:automationPoints"),
    operation<[](Input& r) {
        return automation_points(r, ReplaceSourceControlRange{entity<SourceId>(r), midi_control(r), tick(r), tick(r), {}});
    }>("sources.replace-control-range", "source:sourceId control:string start:tick end:tick points:automationPoints"),
    operation<[](Input& r) { return MoveSourceNotes{entity<SourceId>(r), tick(r), r.integer<int>(), note_ids(r)}; }>(
        "sources.move-notes", "source:sourceId offset:tick semitones:i32 notes:noteIds"),
    operation<[](Input& r) { return QuantizeSourceNotes{entity<SourceId>(r), tick(r), note_ids(r)}; }>(
        "sources.quantize-notes", "source:sourceId step:tick notes:noteIds"),
    operation<[](Input& r) { return DuplicateSourceNotes{entity<SourceId>(r), note_ids(r)}; }>(
        "sources.duplicate-notes", "source:sourceId notes:noteIds", "note"),
    operation<[](Input& r) { return SetTrackGain{entity<TrackId>(r), r.integer<int>()}; }>(
        "tracks.set-gain", "track:trackId gain:i32"),
    operation<[](Input& r) { return SetTrackPan{entity<TrackId>(r), r.integer<int>()}; }>(
        "tracks.set-pan", "track:trackId pan:i32"),
    operation<[](Input& r) { return SetTrackMute{entity<TrackId>(r), flag(r)}; }>(
        "tracks.set-mute", "track:trackId mute:u32"),
    operation<[](Input& r) { return SetTrackPolarity{entity<TrackId>(r), flag(r)}; }>(
        "tracks.set-polarity", "track:trackId inverted:u32"),
    operation<[](Input& r) {
        const auto track = entity<TrackId>(r);
        const auto first = r.integer<unsigned>(), channels = r.integer<unsigned>();
        const auto armed = flag(r), monitor = flag(r);
        return SetTrackInput{track, {first, channels, armed, monitor}};
    }>("tracks.set-input", "track:trackId input:u32 channels:u32 armed:u32 monitor:u32"),
    operation<[](Input& r) { return SetTrackSolo{entity<TrackId>(r), flag(r)}; }>(
        "tracks.set-solo", "track:trackId solo:u32"),
    operation<[](Input& r) { return SetMasterGain{r.integer<int>()}; }>("master.set-gain", "gain:i32"),
    operation<[](Input& r) { return AssignInstrument{entity<TrackId>(r), r.name()}; }>(
        "devices.assign-instrument", "track:trackId type:string"),
    operation<[](Input& r) { return RemoveInstrument{entity<TrackId>(r)}; }>(
        "devices.remove-instrument", "track:trackId"),
    operation<[](Input& r) { return parameter_value(r, SetDeviceParameter{entity<TrackId>(r), r.name(), {}}); }>(
        "devices.set-parameter", "track:trackId parameter:string value:string"),
    operation<[](Input& r) { return InvokeDeviceOperation{entity<TrackId>(r), r.name(), operation_arguments(r)}; }>(
        "devices.invoke", "track:trackId operation:string arguments:string"),
    operation<[](Input& r) { return ResetDeviceParameters{entity<TrackId>(r)}; }>(
        "devices.reset-parameters", "track:trackId"),
    operation<[](Input& r) { return ApplyDevicePreset{entity<TrackId>(r), r.word()}; }>(
        "devices.apply-preset", "track:trackId preset:digest"),
    operation<[](Input& r) { return SetDeviceLabel{entity<TrackId>(r), r.name(), r.flag_or(false)}; }>(
        "devices.set-label", "track:trackId label:string outdated:u32?"),
    operation<[](Input& r) { return AddLibrarySound{r.word(), r.given() ? r.name() : std::string{}}; }>(
        "assets.add-from-library", "sound:digest name:string?", "audioAsset"),
    operation<[](Input& r) { return RenameAudioAsset{entity<AudioAssetId>(r), r.name()}; }>(
        "assets.rename", "asset:audioAssetId name:string"),
    operation<[](Input& r) {
        return SetAssetTempo{entity<AudioAssetId>(r), {r.integer<unsigned>(), r.integer<std::uint64_t>(), r.integer<unsigned>()}};
    }>("assets.set-tempo", "asset:audioAssetId milliBpm:u32 firstBeat:u32 beatsPerBar:u32"),
    operation<[](Input& r) { return ClearAssetTempo{entity<AudioAssetId>(r)}; }>(
        "assets.clear-tempo", "asset:audioAssetId"),
    operation<[](Input& r) { return RemoveAudioAsset{entity<AudioAssetId>(r)}; }>(
        "assets.remove", "asset:audioAssetId"),
    operation<[](Input& r) { return BindDeviceAudio{entity<TrackId>(r), r.name(), entity<AudioAssetId>(r)}; }>(
        "devices.bind-audio", "track:trackId binding:string asset:audioAssetId"),
    operation<[](Input& r) { return AddPattern{r.name(), tick(r)}; }>("patterns.add", "name:string length:tick", "pattern"),
    operation<[](Input& r) { return RenamePattern{entity<PatternId>(r), r.name()}; }>(
        "patterns.rename", "pattern:patternId name:string"),
    operation<[](Input& r) { return ResizePattern{entity<PatternId>(r), tick(r)}; }>(
        "patterns.resize", "pattern:patternId length:tick"),
    operation<[](Input& r) { return DuplicatePattern{entity<PatternId>(r), r.name()}; }>(
        "patterns.duplicate", "pattern:patternId name:string", "pattern"),
    operation<[](Input& r) { return RemovePattern{entity<PatternId>(r)}; }>("patterns.remove", "pattern:patternId"),
    operation<[](Input& r) { return AddPatternLane{entity<PatternId>(r), entity<TrackId>(r), r.name(), entity<SourceId>(r)}; }>(
        "pattern-lanes.add", "pattern:patternId track:trackId name:string source:sourceId", "patternLane"),
    operation<[](Input& r) { return RenamePatternLane{entity<PatternId>(r), entity<PatternLaneId>(r), r.name()}; }>(
        "pattern-lanes.rename", "pattern:patternId lane:patternLaneId name:string"),
    operation<[](Input& r) { return BindPatternLane{entity<PatternId>(r), entity<PatternLaneId>(r), entity<TrackId>(r)}; }>(
        "pattern-lanes.bind-track", "pattern:patternId lane:patternLaneId track:trackId"),
    operation<[](Input& r) { return ReorderPatternLane{entity<PatternId>(r), entity<PatternLaneId>(r), r.integer<std::size_t>()}; }>(
        "pattern-lanes.reorder", "pattern:patternId lane:patternLaneId position:u32"),
    operation<[](Input& r) { return RemovePatternLane{entity<PatternId>(r), entity<PatternLaneId>(r)}; }>(
        "pattern-lanes.remove", "pattern:patternId lane:patternLaneId"),
    operation<[](Input& r) { return PlacePattern{entity<PatternId>(r), tick(r)}; }>(
        "pattern-placements.add", "pattern:patternId start:tick", "patternPlacement"),
    operation<[](Input& r) { return MovePatternPlacement{entity<PatternPlacementId>(r), tick(r)}; }>(
        "pattern-placements.move", "placement:patternPlacementId start:tick"),
    operation<[](Input& r) { return DuplicatePatternPlacement{entity<PatternPlacementId>(r), tick(r), flag(r)}; }>(
        "pattern-placements.duplicate", "placement:patternPlacementId start:tick independent:u32", "patternPlacement"),
    operation<[](Input& r) { return MakePatternUnique{entity<PatternPlacementId>(r)}; }>(
        "pattern-placements.make-unique", "placement:patternPlacementId", "pattern"),
    operation<[](Input& r) { return RemovePatternPlacement{entity<PatternPlacementId>(r)}; }>(
        "pattern-placements.remove", "placement:patternPlacementId"),
    operation<[](Input& r) { return AddChildTrack{entity<TrackId>(r), r.name()}; }>(
        "tracks.add-child", "parent:trackId name:string", "track"),
    operation<[](Input& r) { return SetTrackParent{entity<TrackId>(r), entity<TrackId>(r)}; }>(
        "tracks.set-parent", "track:trackId parent:trackId"),
    operation<[](Input& r) { return SetTrackAudio{entity<TrackId>(r), entity<AudioAssetId>(r), tick(r)}; }>(
        "tracks.set-audio", "track:trackId asset:audioAssetId start:tick", "audioRegion"),
    operation<[](Input& r) { return MoveTrack{entity<TrackId>(r), entity<TrackId>(r), r.integer<std::size_t>()}; }>(
        "tracks.move", "track:trackId parent:trackId position:u32"),
    operation<[](Input& r) {
        return AddInstrumentFromItem{entity<AudioRegionId>(r), r.name(), r.integer_or<std::uint64_t>(0), r.integer_or<std::uint64_t>(0),
                                     r.flag_or(false)};
    }>("tracks.add-from-item", "region:audioRegionId type:string offset:u32? frames:u32? slices:u32?", "track"),
    operation<[](Input& r) { return SplitClip{entity<ClipId>(r), tick(r)}; }>("clips.split", "clip:clipId at:tick", "clip"),
    operation<[](Input& r) {
        return AddAudioRegion{entity<TrackId>(r), entity<AudioAssetId>(r), tick(r), r.integer<std::uint64_t>(), r.integer<std::uint64_t>()};
    }>("audio-regions.add", "track:trackId asset:audioAssetId start:tick offset:u32 frames:u32", "audioRegion"),
    operation<[](Input& r) { return MoveAudioRegion{entity<AudioRegionId>(r), entity<TrackId>(r), tick(r)}; }>(
        "audio-regions.move", "region:audioRegionId track:trackId start:tick"),
    operation<[](Input& r) {
        return TrimAudioRegion{entity<AudioRegionId>(r), tick(r), r.integer<std::uint64_t>(), r.integer<std::uint64_t>()};
    }>("audio-regions.trim", "region:audioRegionId start:tick offset:u32 frames:u32"),
    // Optional fields (`?`) come last and take their default when left out (ADR-097).
    operation<[](Input& r) {
        return PlaceAudioRegion{entity<TrackId>(r), entity<AudioAssetId>(r), tick(r), r.integer<std::uint64_t>(), r.integer<std::uint64_t>(),
                                r.integer_or<std::uint64_t>(0), r.integer_or(unit_stretch), r.integer_or(0), r.integer_or<std::uint64_t>(0),
                                r.integer_or<std::uint64_t>(0), r.integer_or(0), r.flag_or(false)};
    }>("audio-regions.place", "track:trackId asset:audioAssetId at:tick offset:u32 frames:u32 snap:u32? stretch:u32? pitch:i32? fadeIn:u32? "
                              "fadeOut:u32? gain:i32? reversed:u32?", "audioRegion"),
    operation<[](Input& r) { return AlignAudioRegion{entity<AudioRegionId>(r), entity<TrackId>(r), tick(r)}; }>(
        "audio-regions.align", "region:audioRegionId track:trackId at:tick"),
    operation<[](Input& r) { return DuplicateAudioRegion{entity<AudioRegionId>(r), entity<TrackId>(r), tick(r)}; }>(
        "audio-regions.duplicate", "region:audioRegionId track:trackId at:tick", "audioRegion"),
    operation<[](Input& r) {
        return RepeatAudioRegion{entity<AudioRegionId>(r), r.integer<std::uint32_t>(), tick(r), r.integer_or(0), r.integer_or(0)};
    }>("audio-regions.add-repeats", "region:audioRegionId count:u32 step:tick pitch:i32? gain:i32?", "audioRegion"),
    operation<[](Input& r) { return SetRegionSnap{entity<AudioRegionId>(r), r.integer<std::uint64_t>()}; }>(
        "audio-regions.set-snap", "region:audioRegionId snap:u32"),
    operation<[](Input& r) { return SplitAudioRegion{entity<AudioRegionId>(r), tick(r)}; }>(
        "audio-regions.split", "region:audioRegionId at:tick", "audioRegion"),
    operation<[](Input& r) { return RemoveAudioRegion{entity<AudioRegionId>(r)}; }>(
        "audio-regions.remove", "region:audioRegionId"),
    operation<[](Input& r) { return AddGroup{r.name()}; }>(
        "groups.add", "name:string", "group"),
    operation<[](Input& r) { return RemoveGroup{entity<GroupId>(r)}; }>(
        "groups.remove", "group:groupId"),
    operation<[](Input& r) { return SetGroupGain{entity<GroupId>(r), r.integer<int>()}; }>(
        "groups.set-gain", "group:groupId gain:i32"),
    operation<[](Input& r) { return SetOutput{entity<TrackId>(r), entity<GroupId>(r)}; }>(
        "routing.output", "track:trackId destination:groupId"),
    operation<[](Input& r) { return SetSend{entity<TrackId>(r), entity<GroupId>(r), r.integer<int>()}; }>(
        "routing.send", "track:trackId destination:groupId gain:i32", "send"),
    operation<[](Input& r) { return AddSend{entity<TrackId>(r), entity<GroupId>(r), r.integer<int>(), flag(r)}; }>(
        "routing.add-send", "track:trackId destination:groupId gain:i32 pre:u32", "send"),
    operation<[](Input& r) { return RemoveSend{entity<SendId>(r)}; }>("routing.remove-send", "send:sendId"),
    operation<[](Input& r) { return SetSendGain{entity<SendId>(r), r.integer<int>()}; }>(
        "routing.set-send-gain", "send:sendId gain:i32"),
    operation<[](Input& r) { return SetSendDestination{entity<SendId>(r), entity<GroupId>(r)}; }>(
        "routing.set-send-destination", "send:sendId destination:groupId"),
    operation<[](Input& r) { return SetSendPre{entity<SendId>(r), flag(r)}; }>(
        "routing.set-send-pre", "send:sendId pre:u32"),
    operation<[](Input& r) { return SetSendEnabled{entity<SendId>(r), flag(r)}; }>(
        "routing.set-send-enabled", "send:sendId enabled:u32"),
    operation<[](Input& r) { return AddInsert{r.integer<std::uint64_t>(), r.name(), r.integer<int>()}; }>(
        "inserts.add", "channel:channelId type:string value:i32", "slot"),
    operation<[](Input& r) { return RemoveInsert{r.integer<std::uint64_t>(), entity<SlotId>(r)}; }>(
        "inserts.remove", "channel:channelId slot:slotId"),
    operation<[](Input& r) { return MoveInsert{r.integer<std::uint64_t>(), entity<SlotId>(r), r.integer<unsigned>()}; }>(
        "inserts.move", "channel:channelId slot:slotId position:u32"),
    operation<[](Input& r) { return BypassInsert{r.integer<std::uint64_t>(), entity<SlotId>(r), flag(r)}; }>(
        "inserts.bypass", "channel:channelId slot:slotId bypass:u32"),
    operation<[](Input& r) { return BypassEffects{r.integer<std::uint64_t>(), flag(r)}; }>(
        "inserts.bypass-all", "channel:channelId bypass:u32"),
    operation<[](Input& r) {
        return SetInsertKey{r.integer<std::uint64_t>(), entity<SlotId>(r), {r.integer<std::uint64_t>(), flag(r)}};
    }>("inserts.set-key", "channel:channelId slot:slotId source:channelId pre:u32"),
    operation<[](Input& r) { return SetInsertNotes{r.integer<std::uint64_t>(), entity<SlotId>(r), entity<TrackId>(r)}; }>(
        "inserts.set-notes", "channel:channelId slot:slotId source:trackId"),
    operation<[](Input& r) { return BindInsertAudio{r.integer<std::uint64_t>(), entity<SlotId>(r), r.name(), entity<AudioAssetId>(r)}; }>(
        "inserts.bind-audio", "channel:channelId slot:slotId binding:string asset:audioAssetId"),
    operation<[](Input& r) { return SetInsert{r.integer<std::uint64_t>(), entity<SlotId>(r), r.integer<int>()}; }>(
        "inserts.set", "channel:channelId slot:slotId value:i32"),
    operation<[](Input& r) {
        return parameter_value(r, SetInsertParameter{r.integer<std::uint64_t>(), entity<SlotId>(r), r.name(), {}});
    }>("inserts.set-parameter", "channel:channelId slot:slotId parameter:string value:string"),
    operation<[](Input& r) { return ApplyInsertPreset{r.integer<std::uint64_t>(), entity<SlotId>(r), r.word()}; }>(
        "inserts.apply-preset", "channel:channelId slot:slotId preset:digest"),
    operation<[](Input& r) { return SetInsertLabel{r.integer<std::uint64_t>(), entity<SlotId>(r), r.name(), r.flag_or(false)}; }>(
        "inserts.set-label", "channel:channelId slot:slotId label:string outdated:u32?"),
    // API-010 (ADR-036): provider-declared mutations, named by the operation IDs discovery lists per device type.
    operation<[](Input& r) {
        return InvokeInsertOperation{r.integer<std::uint64_t>(), entity<SlotId>(r), r.name(), operation_arguments(r)};
    }>("inserts.invoke", "channel:channelId slot:slotId operation:string arguments:string"),
    operation<[](Input& r) {
        return automation_points(r, SetAutomation{r.integer<std::uint64_t>(), {r.integer<std::uint64_t>()}, r.name(), {}});
    }>("automation.set", "channel:channelId slot:slotId parameter:string points:automationPoints"),
    operation<[](Input& r) {
        return automation_points(r, AddAutomationPoints{r.integer<std::uint64_t>(), {r.integer<std::uint64_t>()}, r.name(), {}}, false);
    }>("automation.add-points", "channel:channelId slot:slotId parameter:string points:automationPoints"),
    operation<[](Input& r) {
        return automation_points(r, ReplaceAutomationRange{r.integer<std::uint64_t>(), {r.integer<std::uint64_t>()}, r.name(), tick(r), tick(r), {}});
    }>("automation.replace-range", "channel:channelId slot:slotId parameter:string start:tick end:tick points:automationPoints"),
    operation<[](Input& r) {
        return RepeatAutomationRange{r.integer<std::uint64_t>(), {r.integer<std::uint64_t>()}, r.name(), tick(r), tick(r),
                                     r.integer<std::uint32_t>()};
    }>("automation.repeat-range", "channel:channelId slot:slotId parameter:string start:tick end:tick times:u32"),
    operation<[](Input& r) {
        return RemoveAutomationRange{r.integer<std::uint64_t>(), {r.integer<std::uint64_t>()}, r.name(), tick(r), tick(r)};
    }>("automation.remove-range", "channel:channelId slot:slotId parameter:string start:tick end:tick"),
    operation<[](Input& r) {
        return SetRegionFades{entity<AudioRegionId>(r), r.integer<std::uint64_t>(), r.integer<std::uint64_t>()};
    }>("audio-regions.set-fades", "region:audioRegionId fadeIn:u32 fadeOut:u32"),
    operation<[](Input& r) {
        return SetRegionProperties{entity<AudioRegionId>(r), r.integer<int>(), flag(r), flag(r), r.integer<std::uint32_t>()};
    }>("audio-regions.set-properties", "region:audioRegionId gain:i32 muted:u32 reversed:u32 colour:u32"),
    operation<[](Input& r) {
        return SetRegionTimePitch{entity<AudioRegionId>(r), r.integer<std::uint32_t>(), r.integer<int>()};
    }>("audio-regions.set-time-pitch", "region:audioRegionId stretch:u32 pitch:i32"),
    operation<[](Input& r) {
        return SetRegionSpeed{entity<AudioRegionId>(r), r.integer<int>()};
    }>("audio-regions.set-speed", "region:audioRegionId pitch:i32"),
    operation<[](Input& r) {
        return SetRegionGroup{entity<AudioRegionId>(r), r.integer<std::uint32_t>()};
    }>("audio-regions.set-group", "region:audioRegionId group:u32"),
    operation<[](Input& r) {
        return SetTakeGain{entity<AudioRegionId>(r), r.integer<int>()};
    }>("audio-regions.set-take-gain", "region:audioRegionId gain:i32"),
    operation<[](Input& r) {
        return AddTake{entity<AudioRegionId>(r), entity<AudioAssetId>(r), r.integer<std::uint64_t>(), flag(r)};
    }>("audio-regions.add-take", "region:audioRegionId asset:audioAssetId offset:u32 select:u32"),
    operation<[](Input& r) {
        return SelectTake{entity<AudioRegionId>(r), r.integer<std::uint32_t>()};
    }>("audio-regions.select-take", "region:audioRegionId index:u32"),
    operation<[](Input& r) {
        return RemoveTake{entity<AudioRegionId>(r), r.integer<std::uint32_t>(), flag(r)};
    }>("audio-regions.remove-take", "region:audioRegionId index:u32 others:u32"),
    operation<[](Input& r) { return GlueAudioRegions{id_list<AudioRegionId>(r)}; }>(
        "audio-regions.glue", "regions:audioRegionIds", "audioRegion"),
    operation<[](Input& r) { return AddMarker{r.name(), tick(r), tick(r)}; }>(
        "markers.add", "name:string start:tick length:tick", "marker"),
    operation<[](Input& r) { return RenameMarker{entity<MarkerId>(r), r.name()}; }>(
        "markers.rename", "marker:markerId name:string"),
    operation<[](Input& r) { return MoveMarker{entity<MarkerId>(r), tick(r)}; }>(
        "markers.move", "marker:markerId start:tick"),
    operation<[](Input& r) { return ResizeMarker{entity<MarkerId>(r), tick(r)}; }>(
        "markers.resize", "marker:markerId length:tick"),
    operation<[](Input& r) { return RemoveMarker{entity<MarkerId>(r)}; }>("markers.remove", "marker:markerId"),
    operation<[](Input& r) { return SetMidiOutput{entity<TrackId>(r), {r.name(), r.name(), r.integer<unsigned>(),
        r.integer<unsigned>(), r.integer<unsigned>(), r.integer<unsigned>()}}; }>(
        "tracks.set-midi-output", "track:trackId midiOutput:string midiOutputName:string midiOutputChannel:u32 bankMsb:u32 bankLsb:u32 program:u32"),
    operation<[](Input& r) { return SetMidiInput{entity<TrackId>(r), {r.name(), r.name(), r.integer<unsigned>()}}; }>(
        "tracks.set-midi-input", "track:trackId midiInput:string midiName:string midiChannel:u32"),
    operation<[](Input& r) { return SetTrackRole{entity<TrackId>(r), item_named<TrackRole>(track_roles, r.name())}; }>(
        "tracks.set-role", "track:trackId role:string"),
    operation<[](Input& r) {
        const auto kind = item_named<RelationKind>(relation_kinds, r.name());
        const auto from = entity<TrackId>(r), to = entity<TrackId>(r);
        const auto state = item_named<RelationState>(relation_states, r.name());
        const auto author = item_named<RelationAuthor>(relation_authors, r.name());
        return AddRelation{kind, from, to, state, author, r.name()};
    }>("relations.add", "kind:string from:trackId to:trackId state:string author:string note:string", "relation"),
    operation<[](Input& r) { return SetRelationState{entity<RelationId>(r), item_named<RelationState>(relation_states, r.name())}; }>(
        "relations.set-state", "relation:relationId state:string"),
    operation<[](Input& r) { return SetRelationNote{entity<RelationId>(r), r.name()}; }>(
        "relations.set-note", "relation:relationId note:string"),
    operation<[](Input& r) { return MeasureRelation{entity<RelationId>(r)}; }>("relations.measure", "relation:relationId"),
    operation<[](Input& r) { return RemoveRelation{entity<RelationId>(r)}; }>("relations.remove", "relation:relationId"),
    operation<[](Input& r) {
        const auto name = r.name(), source = long_text(r), arguments = r.given() ? long_text(r) : std::string{};
        return AddScript{name, source, arguments, r.integer_or<std::uint64_t>(0)};
    }>("scripts.add", "name:string source:text arguments:text? seed:u64?", "script"),
    operation<[](Input& r) { return RenameScript{entity<ScriptId>(r), r.name()}; }>("scripts.rename", "script:scriptId name:string"),
    operation<[](Input& r) { return SetScriptSource{entity<ScriptId>(r), long_text(r)}; }>("scripts.set-source", "script:scriptId source:text"),
    operation<[](Input& r) { return AppendScriptSource{entity<ScriptId>(r), long_text(r)}; }>("scripts.append-source", "script:scriptId source:text"),
    operation<[](Input& r) { return SetScriptArguments{entity<ScriptId>(r), long_text(r), r.integer<std::uint64_t>()}; }>(
        "scripts.set-arguments", "script:scriptId arguments:text seed:u64"),
    operation<[](Input& r) {
        const auto next = [&] { return r.integer<std::uint64_t>(); };
        const auto script = entity<ScriptId>(r);
        const auto first = next(), end = next(), first_source = next(), end_source = next();
        return SetScriptResults{script, {first, end, first_source, end_source}};
    }>("scripts.set-results", "script:scriptId first:u64 end:u64 firstSource:u64 endSource:u64"),
    operation<[](Input& r) { return RemoveScript{entity<ScriptId>(r)}; }>("scripts.remove", "script:scriptId"),
    operation<[](Input& r) { return TryVariant{row_list(r), tick(r), tick(r), r.name()}; }>(
        "variants.try", "tracks:trackIds start:tick length:tick name:string", "variant"),
    operation<[](Input& r) { return SelectVariant{row_list(r), tick(r), tick(r), {r.integer<std::uint64_t>()}}; }>(
        "variants.select", "tracks:trackIds start:tick length:tick variant:variantId"),
    operation<[](Input& r) { return TrySound{channel_list(r), r.name()}; }>("variants.try-sound", "channels:channelIds name:string", "variant"),
    operation<[](Input& r) { return SelectSound{channel_list(r), {r.integer<std::uint64_t>()}}; }>(
        "variants.select-sound", "channels:channelIds variant:variantId"),
    operation<[](Input& r) {
        const auto channel = r.integer<std::uint64_t>();
        const auto variant = VariantId{r.integer<std::uint64_t>()};
        return SendSoundSettings{channel, variant, setting_names(r.name())};
    }>("variants.send-settings", "channel:channelId variant:variantId settings:string"),
    operation<[](Input& r) {
        const auto variant = VariantId{r.integer<std::uint64_t>()};
        const auto asset = entity<AudioAssetId>(r);
        return KeepAudio{variant, asset, r.integer_or<std::uint64_t>(0)};
    }>("variants.keep-audio", "variant:variantId asset:assetId time:u64?"),
    operation<[](Input& r) { return ForgetAudio{VariantId{r.integer<std::uint64_t>()}}; }>("variants.forget-audio", "variant:variantId"),
    operation<[](Input& r) { return RenameVariant{entity<VariantId>(r), r.name()}; }>("variants.rename", "variant:variantId name:string"),
    operation<[](Input& r) { return SetVariantColour{entity<VariantId>(r), r.integer<std::uint32_t>()}; }>(
        "variants.set-colour", "variant:variantId colour:u32"),
    operation<[](Input& r) { return PutAwayVariant{entity<VariantId>(r), flag(r)}; }>("variants.put-away", "variant:variantId away:u32"),
    operation<[](Input& r) { return RemoveVariant{entity<VariantId>(r)}; }>("variants.remove", "variant:variantId"),
};
static_assert([] {
    // Local media handles and editor-owned opaque checkpoints have no wire decoders.
    if (operations.size() + 4 != std::variant_size_v<CommandVariant>) return false;
    constexpr auto local = command_index<AdmitAudioAsset>(std::make_index_sequence<std::variant_size_v<CommandVariant>>{});
    constexpr auto reattach = command_index<ReattachAudioAsset>(std::make_index_sequence<std::variant_size_v<CommandVariant>>{});
    constexpr auto checkpoint = command_index<CheckpointDeviceState>(std::make_index_sequence<std::variant_size_v<CommandVariant>>{});
    constexpr auto insert_checkpoint = command_index<CheckpointInsertState>(std::make_index_sequence<std::variant_size_v<CommandVariant>>{});
    for (std::size_t i = 0; i < operations.size(); ++i)
        if (operations[i].kind == local || operations[i].kind == reattach || operations[i].kind == checkpoint ||
            operations[i].kind == insert_checkpoint) return false;
    for (std::size_t i = 0; i < operations.size(); ++i)
        for (std::size_t j = i + 1; j < operations.size(); ++j)
            if (operations[i].name == operations[j].name || operations[i].kind == operations[j].kind) return false;
    return true;
}());

std::span<const std::string_view> field_choices(std::string_view operation, std::string_view key) {
    if (operation == "tracks.set-role" && key == "role") return track_roles;
    if (!operation.starts_with("relations.")) return {};
    return key == "kind" ? std::span<const std::string_view>(relation_kinds) : key == "state" ? std::span<const std::string_view>(relation_states)
         : key == "author" ? std::span<const std::string_view>(relation_authors) : std::span<const std::string_view>{};
}

// Operations on a version, where Original is one, and not on a variant itself.
bool takes_original(std::string_view operation) {
    return operation.starts_with("variants.select") || operation == "variants.send-settings" || operation == "variants.keep-audio" || operation == "variants.forget-audio";
}

void write_fields(std::ostream& out, std::string_view input, std::string_view operation_name) {
    out << '[';
    bool first = true;
    while (!input.empty()) {
        const auto end = input.find(' ');
        const auto field = input.substr(0, end);
        const auto colon = field.find(':');
        const auto key = field.substr(0, colon);
        const auto [type, optional] = typed_input::declared_type(field);
        const bool placed = operation_name.starts_with("audio-regions.") && key == "at" && operation_name != "audio-regions.split";
        if (!first) out << ',';
        first = false;
        out << "{\"name\":\"" << key << "\",\"type\":\"" << type << "\",\"required\":" << (optional ? "false" : "true");
        if ((key == "offset" || key == "frames") && type == "u32") {
            out << ",\"unit\":\"asset-frame\",\"minimum\":" << (key == "frames" && !optional ? 1 : 0)
                << ",\"maximum\":" << max_audio_asset_samples;
            if (optional) out << ",\"default\":0,\"meaning\":\"part of the item in frames of its source; without both, the whole item\"";
        } else if (type == "text") {
            const bool arguments = key == "arguments";
            out << ",\"maxUtf8Bytes\":" << (arguments ? max_script_argument_bytes : max_script_bytes)
                << ",\"encoding\":\"a quoted string with \\\\n for a new line, \\\\t, \\\\r and \\\\\\\\; record must fit within maxRecordBytes\"";
            if (arguments) out << ",\"meaning\":\"a JSON object that the script reads as kj.args, or empty\"" << (optional ? ",\"default\":\"\"" : "");
            else out << ",\"meaning\":\"" << (operation_name == "scripts.append-source" ? "more of the program, for one that does not fit in a record"
                                                                                    : "the Lua program. It is saved, not run") << "\"";
        } else if (type == "u64") {
            out << ",\"minimum\":0,\"maximum\":" << max_entity_id;
            if (key == "seed") out << (optional ? ",\"default\":0" : "") << ",\"meaning\":\"of math.random\"";
            else out << ",\"meaning\":\"range of the " << (key.ends_with("Source") ? "source" : "entity") << " IDs that the script made, end excluded; 0 and 0 for none\"";
        } else if (type == "tick") {
            const bool scope = operation_name == "variants.try" || operation_name == "variants.select";
            const auto unit = (key == "at" || key == "end") ? "project-tick" : key != "start" ? "tick" : operation_name == "sources.add-note" ? "source-tick" :
                              operation_name.starts_with("midi.") ? "clip-tick" : "project-tick";
            out << ",\"unit\":\"" << unit << "\",\"minimum\":" << (key == "offset" ? -max_tick : key == "start" || placed || scope || operation_name.starts_with("markers.") ? 0 : 1)
                << ",\"maximum\":" << max_tick;
            if (scope && key == "length") out << ",\"meaning\":\"0 reaches the end of the song, so start 0 and length 0 are the whole track\"";
            if (placed) out << ",\"meaning\":\"where the snap point lands, or the start of an item without one\"";
        } else if (operation_name.starts_with("audio-regions.") && key == "pitch") {
            // Items move in cents; the notes below in semitones. A repeat adds them to every copy.
            out << ",\"unit\":\"cents\",\"minimum\":" << -max_region_pitch << ",\"maximum\":" << max_region_pitch << ",\"default\":0";
        } else if (key == "pitch" || key == "velocity" || key == "semitones") {
            out << ",\"unit\":\"" << (key == "velocity" ? "midi-velocity" : "semitone")
                << "\",\"minimum\":" << (key == "velocity" ? 1 : key == "semitones" ? -127 : 0) << ",\"maximum\":127";
        } else if (key == "midiOutputChannel") {
            out << ",\"minimum\":1,\"maximum\":16,\"default\":1";
        } else if (key == "bankMsb" || key == "bankLsb" || key == "program") {
            out << ",\"minimum\":0,\"maximum\":128,\"default\":128,\"meaning\":\"0 to 127, 128 omits this message\"";
        } else if (key == "midiChannel") {
            out << ",\"minimum\":0,\"maximum\":16,\"default\":0,\"meaning\":\"1 to 16, zero accepts all channels\"";
        } else if (key == "midiInput" || key == "midiName") {
            out << ",\"default\":\"\",\"meaning\":\"Input ID and name from midi.inputs, both empty for all ports, otherwise 1 to 160 UTF-8 bytes each\"";
        } else if (key == "milliBpm") {
            out << ",\"unit\":\"milli-BPM\",\"minimum\":" << min_tempo << ",\"maximum\":" << max_tempo;
        } else if (key == "firstBeat") {
            out << ",\"unit\":\"asset-frame\",\"minimum\":0,\"maximum\":" << max_audio_asset_samples - 1;
        } else if (key == "beatsPerBar") {
            out << ",\"minimum\":1,\"maximum\":" << max_beats_per_bar;
        } else if (key == "numerator" || key == "denominator") {
            out << ",\"minimum\":1,\"maximum\":32";
        } else if (key == "fadeIn" || key == "fadeOut") {
            out << ",\"unit\":\"asset-frame\",\"minimum\":0,\"maximum\":" << max_audio_asset_samples;
            if (optional) out << ",\"default\":0";
        } else if (operation_name.starts_with("audio-regions.") && key == "snap") {
            out << ",\"unit\":\"asset-frame\",\"minimum\":0,\"maximum\":" << max_audio_asset_samples - 1
                << ",\"default\":0,\"meaning\":\"source frames that play before the accent, 0 for none\"";
        } else if (operation_name == "audio-regions.add-repeats" && key == "count") {
            out << ",\"minimum\":1,\"maximum\":" << max_batch;
        } else if (operation_name == "automation.repeat-range" && key == "times") {
            out << ",\"minimum\":1,\"maximum\":" << max_automation_points;
        } else if (type == "automationPoints") {
            const bool allow_none = operation_name != "automation.add-points";
            const bool control = operation_name.starts_with("sources.");
            out << ",\"encoding\":\"" << (allow_none ? "none | " : "")
                << "tick:value,tick:value~curve,... (ascending " << (control ? "source" : "project") << " ticks; record must fit within maxRecordBytes)\""
                << ",\"curve\":\"optional shape of the segment after the point: 0 straight, up to 100 starts slowly, down to -100 starts fast\""
                << ",\"minItems\":" << (allow_none ? 0 : 1) << ",\"maxItems\":" << max_record_automation_points;
            if (control)
                out << ",\"units\":\"MIDI values: pitch-bend " << -pitch_bend_limit << ".." << pitch_bend_limit - 1
                    << " over the instrument's bend range; pressure and cc0 to cc119 0..127\"";
            else out << ",\"units\":\"slot 0 gain: centi-dB " << silent_gain << ".." << max_gain << " before the fader, which multiplies it; slot 0 pan: permille "
                << -pan_limit << ".." << pan_limit << "; slot 0 instrument:PARAMETER of a track, and an effect parameter: with a scale thousandths of its unit; other "
                   "parameters: millionths 0.." << automation_normalized << "; a value may instead carry its unit, such as 200hz or -6db\"";
        } else if (type == "noteList") {
            const bool allow_none = operation_name == "sources.replace-notes" || operation_name == "midi.replace-notes";
            const char* unit = operation_name.starts_with("sources.") ? "source-tick" : "clip-tick";
            out << ",\"encoding\":\"" << (allow_none ? "none | " : "")
                << "start,duration,pitch,velocity;... (" << unit << " start 0.." << max_tick
                << ", duration 1.." << max_tick << ", pitch 0..127, velocity 1..127; record must fit within maxRecordBytes; transaction capped at "
                << max_bulk_notes << " created IDs)\""
                << ",\"minItems\":" << (allow_none ? 0 : 1) << ",\"maxItems\":" << max_record_notes
                << ",\"maxTransactionNotes\":" << max_bulk_notes << ",\"unit\":\"" << unit << "\""
                << ",\"example\":\"0,480,60,100;480,480,64,90\"";
        } else if (type == "noteIds" || type == "audioRegionIds") {
            out << ",\"encoding\":\"comma-separated IDs\",\"minItems\":1,\"maxItems\":" << max_batch;
        } else if (type == "trackIds") {
            out << ",\"encoding\":\"all, or comma-separated track IDs with 0 for the row of patterns\",\"minItems\":1,\"maxItems\":" << max_batch
                << ",\"meaning\":\"all is every track and the patterns, which is how to try or choose a variant of a section\"";
        } else if (type == "channelIds") {
            out << ",\"encoding\":\"all, or comma-separated track and group IDs with 0 for the master\",\"minItems\":1,\"maxItems\":" << max_batch
                << ",\"meaning\":\"the sound of these channels: instrument, effects, sends, output, fader, pan, polarity and automation of effects and mixer\"";
        } else if (type == "digest") {
            out << ",\"pattern\":\"^[0-9a-f]{64}$\",\"query\":\"" << (key == "sound" ? "library.list" : "presets.list") << '"';
        } else if (const auto choices = field_choices(operation_name, key); !choices.empty()) {
            out << ",\"choices\":[";
            for (std::size_t i = 0; i < choices.size(); ++i) out << (i ? "," : "") << '"' << choices[i] << '"';
            out << ']';
            if (operation_name == "relations.add" && key == "kind")
                out << ",\"meaning\":\"alternative: takes to choose between. double: the same part played again. same-source: recorded from the same "
                       "performance. bleed: the sound of from is heard in to\"";
        } else if (key == "label") {
            out << ",\"maxUtf8Bytes\":160,\"meaning\":\"words about the settings as they are now, such as the file a plug-in loaded; empty removes them. "
                   "Reads mark the label once the settings change\"";
        } else if (key == "outdated") {
            out << ",\"minimum\":0,\"maximum\":1,\"default\":0,\"meaning\":\"1 when the settings may have changed since these words were true\"";
        } else if (operation_name == "variants.send-settings" && key == "settings") {
            out << ",\"encoding\":\"setting names with a space between them, as variants.sound-differences lists them, for example gain insert/12/parameter/threshold\"";
        } else if (operation_name == "variants.keep-audio" && key == "time") {
            out << ",\"minimum\":0,\"maximum\":" << max_entity_id << ",\"default\":0,\"unit\":\"seconds since 1970\",\"meaning\":\"when the audio was rendered, or 0 when unknown\"";
        } else if (operation_name.starts_with("variants.try") && key == "name") {
            out << ",\"maxUtf8Bytes\":160,\"meaning\":\"empty for the next free name, such as "
                << (operation_name == "variants.try" ? "Variant 2" : "Sound 2, or Mix 2 for several channels") << '"';
        } else if (type == "string") {
            out << ",\"maxUtf8Bytes\":"
                << (key == "arguments" ? 160 : operation_name.starts_with("devices.") || operation_name.starts_with("inserts.") ? 96 : 160);
            if (key == "arguments")
                out << ",\"encoding\":\"none | name=b:0|b:1|i:<integer>|f:<decimal>, comma-separated, as the operation declares\"";
            if ((operation_name == "devices.set-parameter" || operation_name == "inserts.set-parameter") && key == "value")
                out << ",\"encoding\":\"b:0|b:1|i:<integer>|f:<decimal>|<number><unit>, in the parameter's unit, such as 120hz, -6db or 250ms\"";
        } else if (key == "value" && type == "i32") {
            out << ",\"minimum\":-2147483648,\"maximum\":2147483647";
        } else if (operation_name == "inserts.move" && key == "position") {
            out << ",\"minimum\":0,\"maximum\":" << max_chain - 1;
        } else if (key == "gain") {
            // Take gain reaches +60 dB so quiet recordings can be normalized (ADR-034); other gains use the mixer range.
            out << ",\"unit\":\"centi-dB\",\"minimum\":" << silent_gain << ",\"maximum\":"
                << (operation_name == "audio-regions.set-take-gain" ? max_take_gain : max_gain)
                << ",\"default\":0,\"silenceValue\":" << silent_gain;
        } else if (key == "pan") {
            out << ",\"unit\":\"permille\",\"minimum\":" << -pan_limit << ",\"maximum\":" << pan_limit << ",\"default\":0";
        } else if (operation_name.starts_with("audio-regions.") && key == "stretch") {
            out << ",\"unit\":\"millionths of the source length\",\"minimum\":" << min_stretch << ",\"maximum\":" << max_stretch
                << ",\"default\":" << unit_stretch;
        } else if (key == "colour") {
            out << ",\"encoding\":\"0xRRGGBB as decimal, 0 for " << (operation_name == "variants.set-colour" ? "none" : "the track colour") << "\",\"minimum\":0,\"maximum\":16777215,\"default\":0";
        } else if (operation_name == "tracks.set-input" && key == "input") {
            out << ",\"minimum\":0,\"maximum\":" << max_recording_input
                << ",\"default\":0,\"meaning\":\"first input of the audio device, counted from 1. 0 for none\"";
        } else if (operation_name == "tracks.set-input" && key == "channels") {
            out << ",\"minimum\":1,\"maximum\":2,\"default\":1";
        } else if (key == "mute" || key == "solo" || key == "inverted" || key == "armed" || key == "monitor" || key == "independent" || key == "bypass" || key == "muted" || key == "reversed" ||
                   key == "select" || key == "others" || key == "ramp" || key == "pre" || key == "away" ||
                   key == "slices") {
            out << ",\"minimum\":0,\"maximum\":1,\"default\":0";
            if (key == "away") out << ",\"meaning\":\"1 keeps the variant but no longer offers it with the others\"";
            if (key == "slices") out << ",\"meaning\":\"1 gives each hit in the selection its own key\"";
        } else if (key == "enabled") {
            out << ",\"minimum\":0,\"maximum\":1,\"default\":1";
        } else if ((operation_name == "pattern-lanes.reorder" || operation_name == "tracks.move") && key == "position") {
            out << ",\"minimum\":0,\"maximum\":" << max_entities - 1;
        } else if (operation_name.starts_with("audio-regions.") && key == "index") {
            out << ",\"minimum\":0,\"maximum\":" << max_audio_takes - 1;
        } else if (operation_name == "audio-regions.set-group" && key == "group") {
            out << ",\"minimum\":0,\"maximum\":4294967295,\"default\":0";
        } else {
            const auto allows_zero = ((operation_name == "tracks.set-parent" || operation_name == "tracks.move") && key == "parent") ||
                                     ((operation_name == "routing.output" || operation_name == "routing.send") && key == "destination") || key == "channel" || (takes_original(operation_name) && key == "variant") || (operation_name.starts_with("automation.") && key == "slot") || ((operation_name == "devices.bind-audio" || operation_name == "inserts.bind-audio" || operation_name == "tracks.set-audio") && key == "asset") ||
                                     ((operation_name == "pattern-lanes.add" || operation_name == "inserts.set-key" || operation_name == "inserts.set-notes") && key == "source");
            out << ",\"minimum\":" << (allows_zero ? 0 : 1)
                << ",\"maximum\":" << max_entity_id;
            if (takes_original(operation_name) && key == "variant") out << ",\"accepts\":\"a variant, or 0 for Original\"";
            if (operation_name == "routing.output" && key == "destination") out << ",\"accepts\":\"a group, the parent track, or 0 for the master\"";
        }
        out << '}';
        if (end == std::string_view::npos) break;
        input.remove_prefix(end + 1);
    }
    out << ']';
}

// The field a record stopped at, from the operation's own input declaration.
CommandFault unread_field(const Record& record, std::string_view input, const std::string& operation) {
    CommandFault where;
    where.operation = operation;
    if (input.empty() || record.position() < 2) return where;
    for (auto skip = record.position() - 2; skip != 0; --skip) {
        const auto space = input.find(' ');
        if (space == std::string_view::npos) return where;
        input.remove_prefix(space + 1);
    }
    const auto field = input.substr(0, input.find(' '));
    const auto colon = field.find(':');
    const auto type = typed_input::declared_type(field).first;
    where.field = field.substr(0, colon);
    if (type == "automationPoints") where.expected = "tick:value,tick:value~curve,...";
    else if (type == "noteList") where.expected = "start,duration,pitch,velocity;...";
    else if (operation.ends_with(".set-parameter") && where.field == "value")
        where.expected = "b:0|b:1|i:<integer>|f:<decimal>|<number><unit>";
    else where.expected = type;
    // Cut long values on a UTF-8 boundary.
    where.received = record.last();
    if (where.received.size() > 80) {
        std::size_t end = 77;
        while (end > 0 && (static_cast<unsigned char>(where.received[end]) & 0xC0) == 0x80) --end;
        where.received = where.received.substr(0, end) + "...";
    }
    return where;
}

} // namespace

namespace {

void read_batch_header(std::istream& stream) {
    std::string line;
    if (!read_record(stream, line)) throw Error(ErrorCode::format, "Missing batch signature");
    Record header(line);
    if (header.word() != "KJ-EDIT") throw Error(ErrorCode::format, "Unknown batch signature");
    if (header.integer<unsigned>() != api_version) throw Error(ErrorCode::version, "Unsupported API version");
    header.end();
}

bool read_command_record(std::istream& stream, std::string& line, std::size_t index) {
    try {
        if (!read_record(stream, line)) return false;
    } catch (const Error& error) {
        throw Error(error.code, "command " + std::to_string(index) + ": " + error.what());
    }
    if (index == max_batch) throw Error(ErrorCode::limit, "Batch command limit exceeded");
    return true;
}

Command read_command(const std::string& line, std::size_t index) {
    std::string name;
    std::string_view input;
    Record record(line);
    try {
        name = record.word();
        const auto op = std::ranges::find(operations, name, &Operation::name);
        std::optional<Command> command;
        if (op != operations.end()) {
            input = op->input;
            Input fields(record);
            command = op->parse(fields);
        } else {
            const auto aliases = legacy::device_operations();
            const auto alias = std::ranges::find(aliases, name, &legacy::Operation::name);
            if (alias == aliases.end()) throw Error(ErrorCode::format, "Unknown command");
            input = alias->fields;
            command = alias->read(record);
        }
        input = {}; // Every field was read; a later error is not about one of them.
        record.end();
        return *std::move(command);
    } catch (const Error& error) {
        std::string prefix = "command " + std::to_string(index);
        if (!name.empty()) prefix += " (" + name + ")";
        auto where = unread_field(record, input, name);
        where.index = index;
        std::string message = prefix + ": " + error.what();
        if (!where.field.empty()) message += " (field " + where.field + ", expected " + where.expected + ")";
        throw Error(error.code, message, std::move(where));
    }
}

// The words of a record. A quoted string is one word, with its quotes.
std::vector<std::string_view> record_words(std::string_view line) {
    std::vector<std::string_view> words;
    for (std::size_t i = 0; i < line.size();) {
        if (line[i] == ' ' || line[i] == '\t' || line[i] == '\r') { ++i; continue; }
        const auto first = i;
        if (line[i] == '"') {
            for (++i; i < line.size() && line[i] != '"'; ++i)
                if (line[i] == '\\') ++i;
            i = std::min(i + 1, line.size());
        } else {
            while (i < line.size() && line[i] != ' ' && line[i] != '\t' && line[i] != '\r') ++i;
        }
        words.push_back(line.substr(first, i - first));
    }
    return words;
}

using CreatedIds = Candidate::Created;

const std::vector<std::uint64_t>& ids_for(const CreatedIds& ids, std::string_view type) noexcept {
    if (type.starts_with("source")) return ids.sources;
    if (type.starts_with("tempoPoint") || type.starts_with("meterPoint")) return ids.timing;
    if (type.starts_with("audioAsset")) return ids.assets;
    return ids.entities;
}

} // namespace

std::vector<Command> read_batch(std::istream& stream) {
    read_batch_header(stream);
    std::vector<Command> commands;
    for (std::string line; read_command_record(stream, line, commands.size());)
        commands.push_back(read_command(line, commands.size()));
    return commands;
}

std::vector<OperationInfo> operation_list() {
    std::vector<OperationInfo> list;
    for (const auto& op : operations) list.push_back({op.name, op.input, op.creates});
    return list;
}

void write_operation_fields(std::ostream& out, const OperationInfo& operation) { write_fields(out, operation.input, operation.name); }

Command read_command(std::string_view operation, const ValueMap& fields) {
    const std::string name(operation);
    const auto op = std::ranges::find(operations, operation, &Operation::name);
    if (op == operations.end()) throw Error(ErrorCode::format, "Unknown operation", {0, name, {}, {}, {}});
    try {
        only_known(op->input, fields);
        Input input(op->input, fields);
        return op->parse(input);
    } catch (const Error& error) {
        auto where = error.fault.value_or(CommandFault{});
        where.operation = name;
        throw Error(error.code, error.what(), std::move(where));
    }
}

std::uint64_t main_created(std::string_view creates, const Candidate::Created& created) noexcept {
    if (creates.empty()) return 0;
    const auto& ids = ids_for(created, creates);
    return ids.empty() ? 0 : ids.front();
}

bool valid_batch_name(std::string_view name) noexcept {
    return name.size() > 1 && name.size() <= 33 && name.front() == '$' && std::ranges::all_of(name.substr(1), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

bool batch_uses_names(std::string_view batch) {
    for (std::size_t start = 0; start < batch.size();) {
        const auto end = std::min(batch.find('\n', start), batch.size());
        for (const auto word : record_words(batch.substr(start, end - start)))
            if (word.front() == '$' || (word.front() != '"' && word.find(",$") != std::string_view::npos)) return true;
        start = end + 1;
    }
    return false;
}

NamedBatch read_named_batch(const std::string& batch, const PreviewBatch& preview) {
    std::istringstream stream(batch);
    read_batch_header(stream);
    NamedBatch result;
    std::map<std::string, CreatedIds, std::less<>> created;
    const auto try_out = [&] {
        try { return preview(result.commands); }
        catch (const Error& error) { throw locate_error(error, result.commands); }
    };
    for (std::string line; read_command_record(stream, line, result.commands.size());) {
        const auto index = result.commands.size();
        auto words = record_words(line);
        const auto refuse = [&](ErrorCode code, const std::string& reason) {
            throw Error(code, "command " + std::to_string(index) + ": " + reason);
        };
        std::string name;
        if (!words.empty() && words.front().starts_with('$')) {
            name = words.front();
            if (!valid_batch_name(name)) refuse(ErrorCode::format, "A name is $ and up to 32 letters, digits, - or _");
            if (words.size() < 3 || words[1] != "=") refuse(ErrorCode::format, "Expected $name = operation");
            if (created.contains(name)) refuse(ErrorCode::invalid, "The name " + name + " is already used");
            words.erase(words.begin(), words.begin() + 2);
        }
        const auto op = words.empty() ? operations.end() : std::ranges::find(operations, words.front(), &Operation::name);
        std::string text;
        std::istringstream fields(op == operations.end() ? std::string{} : std::string(op->input));
        for (std::size_t i = 0; i < words.size(); ++i) {
            std::string type;
            if (i) fields >> type;
            type = typed_input::declared_type(type).first;
            if (i) text += ' ';
            const bool many = type.ends_with("Ids");
            if (!many && !type.ends_with("Id")) { text += words[i]; continue; }
            for (std::size_t start = 0; start <= words[i].size();) {
                const auto end = many ? std::min(words[i].find(',', start), words[i].size()) : words[i].size();
                const auto item = words[i].substr(start, end - start);
                if (start) text += ',';
                if (item.starts_with('$')) {
                    const auto known = created.find(item);
                    if (known == created.end()) refuse(ErrorCode::missing, "Unknown name " + std::string(item));
                    const auto& ids = ids_for(known->second, type);
                    if (ids.empty()) refuse(ErrorCode::invalid, std::string(item) + " does not name a " + type.substr(0, type.rfind("Id")));
                    // A list takes everything the command created, such as the notes of one sources.add-notes.
                    for (std::size_t n = 0; n < (many ? ids.size() : 1); ++n) text += (n ? "," : "") + std::to_string(ids[n]);
                } else {
                    text += item;
                }
                start = end + 1;
            }
        }
        // IDs follow from the commands before, so trying the batch up to here shows what this command creates.
        EditResult before;
        if (!name.empty() && index) before = try_out();
        result.commands.push_back(read_command(text, index));
        if (name.empty()) continue;
        const auto after = try_out();
        CreatedIds ids;
        const auto added = [](const auto& now, const auto& earlier, auto& into) {
            for (auto i = earlier.size(); i < now.size(); ++i) {
                if constexpr (requires { now[i].value; }) into.push_back(now[i].value);
                else into.push_back(now[i]);
            }
        };
        added(after.created, before.created, ids.entities);
        added(after.created_sources, before.created_sources, ids.sources);
        added(after.created_timing, before.created_timing, ids.timing);
        added(after.created_assets, before.created_assets, ids.assets);
        for (const auto* list : {&ids.entities, &ids.sources, &ids.timing, &ids.assets})
            if (!list->empty()) { result.names.emplace(name, list->front()); break; }
        if (!result.names.contains(name)) refuse(ErrorCode::invalid, "This operation creates nothing to name " + name);
        created.emplace(name, std::move(ids));
    }
    return result;
}

void write_batch_names(std::ostream& out, const BatchNames& names) {
    out << '{';
    for (auto name = names.begin(); name != names.end(); ++name)
        out << (name == names.begin() ? "" : ",") << json_quote(name->first) << ":\"" << name->second << '"';
    out << '}';
}

Error locate_error(const Error& error, std::span<const Command> commands) {
    if (!error.fault || !error.fault->operation.empty() || error.fault->index >= commands.size()) return error;
    const auto op = std::ranges::find(operations, commands[error.fault->index].index(), &Operation::kind);
    if (op == operations.end()) return error;
    auto where = *error.fault;
    where.operation = op->name;
    const auto message = "command " + std::to_string(where.index) + " (" + where.operation + "): " + error.what();
    return Error(error.code, message, std::move(where));
}

namespace {
struct ListedDevice { const InstrumentProvider* provider; bool effect; };
std::vector<ListedDevice> listed_instruments(const DeviceCatalog&, bool include_audio);
std::vector<std::string> device_rows(std::span<const ListedDevice>, bool include_audio, std::size_t budget);
void write_kernel_effect(std::ostream&, const EffectProvider&, bool describe);
}

void write_discovery(std::ostream& stream, const DeviceCatalog& devices, Discovery profile, std::size_t device_budget) {
    const bool routing = profile == Discovery::routing;
    const bool patterns = profile == Discovery::patterns || routing;
    const auto assets = profile == Discovery::assets || patterns;
    stream << "{\"apiVersion\":" << api_version << ",\"ticksPerQuarter\":" << ticks_per_quarter
           << ",\"maxBatch\":" << max_batch << ",\"maxRecordBytes\":" << max_record_bytes << ",\"commands\":[\n";
    bool first = true;
    const auto emit = [&](std::string_view name, std::string_view input, std::string_view creates, auto fields) {
        if (!first) stream << ",\n";
        first = false;
        stream << "  {\"name\":\"" << name << "\",\"input\":\"" << input
               << "\",\"permission\":\"project.write\",\"fields\":";
        fields();
        if (name == "assets.add-from-library") stream << ",\"alsoRequires\":[\"library.read\"]";
        if (!creates.empty()) stream << ",\"creates\":\"" << creates << '"';
        stream << ",\"output\":\"snapshot and created IDs\",\"history\":\"one step per changed batch\""
                  ",\"errors\":[\"format\",\"missing\",\"invalid\",\"limit\",\"conflict\"]}";
    };
    for (const auto& op : operations) {
        if (!routing && (op.name == "tempo.set-ramp" || op.name == "midi.add-notes" || op.name == "midi.replace-notes" ||
                         op.name == "sources.add-notes" || op.name == "sources.set-control" || op.name == "sources.replace-control-range" || op.name == "sources.replace-notes" || op.name == "sources.remove-unused" ||
                         op.name == "tracks.set-parent" || op.name == "tracks.add-child" ||
                         op.name == "tracks.set-audio" || op.name == "tracks.add-from-item" || op.name == "tracks.set-polarity" || op.name == "tracks.set-input" || op.name == "tracks.set-midi-output" || op.name == "tracks.set-midi-input" || op.name == "tracks.set-role" || op.name.starts_with("relations.") || op.name.starts_with("scripts.") || op.name.starts_with("variants.") || op.name == "tracks.move" || op.name == "clips.split" ||
                         op.name == "assets.add-from-library" || op.name == "devices.remove-instrument" || op.name == "devices.apply-preset" || op.name == "devices.set-label" ||
                         op.name.starts_with("audio-regions.") || op.name.starts_with("groups.") ||
                         op.name.starts_with("routing.") || op.name.starts_with("inserts.") ||
                         op.name.starts_with("automation.") || op.name.starts_with("markers."))) continue;
        if (op.name.starts_with("pattern") && !patterns) continue;
        if (profile == Discovery::legacy && (op.name.starts_with("tempo.") || op.name.starts_with("meter."))) continue;
        if (op.name == "tracks.set-gain") {
            if (profile == Discovery::legacy || profile == Discovery::timing) break;
            if (profile == Discovery::production)
                for (const auto& alias : legacy::device_operations())
                    emit(alias.name, alias.fields, {}, [&] { legacy::write_device_fields(stream, alias.name); });
        }
        if (op.name.starts_with("devices.") && profile != Discovery::devices && !assets) continue;
        if (op.name.starts_with("assets.") && !assets) continue;
        if ((op.name == "devices.bind-audio" || op.name == "inserts.bind-audio") && !assets) continue;
        emit(op.name, op.input, op.creates, [&] { write_fields(stream, op.input, op.name); });
    }
    stream << "\n]";
    if (profile == Discovery::production) {
        stream << ",\"instrumentTypes\":";
        write_instrument_types(stream, devices, true);
    } else if (profile == Discovery::devices || assets) {
        // Instruments and effects share one budget, because they share one reply.
        auto listed = listed_instruments(devices, assets);
        const auto instruments = listed.size();
        if (routing) for (const auto* provider : devices.processor_effects()) listed.push_back({provider, true});
        const auto rows = device_rows(listed, assets, device_budget);
        stream << ",\"instrumentTypes\":[";
        for (std::size_t i = 0; i < instruments; ++i) stream << (i ? "," : "") << rows[i];
        stream << ']';
        if (routing) {
            stream << ",\"effectTypes\":[";
            first = true;
            const auto separate = [&] { if (!first) stream << ','; first = false; };
            for (const auto* effect : devices.effects()) { separate(); write_kernel_effect(stream, *effect, false); }
            for (auto i = instruments; i < rows.size(); ++i) { separate(); stream << rows[i]; }
            stream << ']';
        }
    }
    stream << ",\"queries\":[\"project.snapshot\"";
    if (assets) stream << ",\"assets.list\",\"resources.tracks\"";
    if (routing) stream << ",\"routing.list\",\"markers.list\",\"relations.list\",\"tracks.connections\",\"scripts.list\",\"scripts.text\",\"scripts.results\",\"variants.list\",\"variants.parts\",\"variants.content\",\"variants.sounds\",\"variants.sound-content\",\"variants.sound-differences\"";
    if (patterns)
        stream << ",\"patterns.list\",\"pattern-lanes.list\",\"pattern-placements.list\",\"clips.list-ordinary\"";
    stream << "],"
              "\"transactions\":[\"preview\",\"commit\",\"undo\",\"redo\"],"
              "\"access\":{\"liveSession\":false,\"scripting\":false,\"mcp\":false,"
                  "\"headless\":[\"new\",\"inspect\",\"validate\",\"preview\",\"apply\",\"render\",\"recover\",\"migrate\"],"
              "\"history\":\"in-process\"}}\n";
}

namespace {
// Linear sample levels, 1.0 at full scale, with enough digits to round-trip a float.
void write_levels(std::ostream& out, const AudioLevels& levels, std::optional<int> normalize = std::nullopt) {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << std::setprecision(9) << "{\"peak\":" << levels.peak << ",\"rms\":" << levels.rms;
    if (normalize) text << ",\"normalizeTakeGain\":" << *normalize;
    text << ",\"channels\":[";
    for (std::size_t i = 0; i < levels.channels.size(); ++i) {
        const auto& channel = levels.channels[i];
        text << (i ? "," : "") << "{\"low\":" << channel.low << ",\"high\":" << channel.high << ",\"rms\":" << channel.rms << '}';
    }
    text << "]}";
    out << text.str();
}
} // namespace

void write_asset_page(std::ostream& out, const Snapshot& snapshot, AudioAssetId after, std::size_t limit) {
    if (limit == 0 || limit > 100) throw Error(ErrorCode::limit, "Asset pages contain between 1 and 100 items");
    const auto& assets = snapshot.project->assets;
    auto it = std::ranges::upper_bound(assets, after, {}, &AudioAsset::id);
    auto last = after;
    out << "{\"revision\":\"" << snapshot.revision << "\",\"items\":[";
    for (std::size_t i = 0; i < limit && it != assets.end(); ++i, ++it) {
        if (i != 0) out << ',';
        last = it->id;
        write_audio_asset(out, *it);
    }
    out << "],\"nextAfter\":";
    if (it != assets.end()) out << last.value;
    else out << "null";
    out << '}';
}

bool contains_text(std::string_view text, std::string_view part) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    return !std::ranges::search(text, part, {}, lower, lower).empty() || part.empty();
}

static void write_missing_sounds(std::ostream& out, const EditResult& result) {
    if (result.missing_sounds.empty()) return;
    out << ",\"missingSounds\":[";
    for (std::size_t i = 0; i < result.missing_sounds.size(); ++i) out << (i ? "," : "") << json_quote(result.missing_sounds[i]);
    out << ']';
}

void write_edit_receipt(std::ostream& out, Revision base, const EditResult& result, bool preview, const BatchNames* names) {
    const auto ids = [&](const auto& values) {
        out << '[';
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (i) out << ',';
            if constexpr (requires { values[i].value; }) out << '"' << values[i].value << '"';
            else out << '"' << values[i] << '"';
        }
        out << ']';
    };
    out << "{\"revision\":\"" << (preview ? base : result.state.revision) << '"';
    if (preview) out << ",\"candidateRevision\":\"" << result.state.revision << '"';
    out << ",\"changed\":" << (result.state.revision != base ? "true" : "false") << ",\"created\":";
    ids(result.created);
    out << ",\"createdSources\":";
    ids(result.created_sources);
    out << ",\"createdTiming\":";
    ids(result.created_timing);
    out << ",\"createdAssets\":";
    ids(result.created_assets);
    if (result.solo_changed) out << ",\"soloChanged\":true";
    write_missing_sounds(out, result);
    if (names) {
        out << ",\"names\":";
        write_batch_names(out, *names);
    }
    out << '}';
}

void write_short_receipt(std::ostream& out, Revision base, const EditResult& result, bool preview, const BatchNames* names) {
    const auto& project = *result.state.project;
    const std::set<std::uint64_t> created(result.created.begin(), result.created.end());
    const std::set<std::uint64_t> timing(result.created_timing.begin(), result.created_timing.end());
    std::map<std::string_view, std::vector<std::uint64_t>> kinds;
    const auto keep = [&](std::string_view kind, const auto& items, const std::set<std::uint64_t>& ids) {
        for (const auto& item : items)
            if (ids.contains(item.id.value)) kinds[kind].push_back(item.id.value);
    };
    std::size_t notes = 0;
    keep("tracks", project.tracks, created);
    for (const auto& track : project.tracks) {
        keep("clips", track.clips, created);
        keep("audioItems", track.regions, created);
        keep("sends", track.sends, created);
        keep("inserts", track.inserts, created);
    }
    keep("groups", project.groups, created);
    for (const auto& group : project.groups) keep("inserts", group.inserts, created);
    keep("inserts", project.master_inserts, created);
    keep("patterns", project.patterns, created);
    for (const auto& pattern : project.patterns) keep("patternLanes", pattern.lanes, created);
    keep("patternPlacements", project.pattern_placements, created);
    keep("markers", project.markers, created);
    keep("relations", project.relations, created);
    keep("scripts", project.scripts, created);
    keep("variants", project.part_variants, created);
    keep("variantParts", project.parts, created);
    keep("variantSounds", project.sounds, created);
    keep("tempoPoints", project.tempos, timing);
    keep("meterPoints", project.meters, timing);
    for (const auto& source : project.sources)
        notes += static_cast<std::size_t>(std::ranges::count_if(source.notes, [&](const Note& note) { return created.contains(note.id.value); }));
    for (const auto id : result.created_sources) kinds["sources"].push_back(id.value);
    for (const auto id : result.created_assets) kinds["assets"].push_back(id.value);

    out << "{\"revision\":\"" << (preview ? base : result.state.revision) << '"';
    if (preview) out << ",\"candidateRevision\":\"" << result.state.revision << '"';
    out << ",\"changed\":" << (result.state.revision != base ? "true" : "false") << ",\"objects\":{";
    bool first = true;
    for (const auto& [kind, ids] : kinds) {
        out << (first ? "\"" : ",\"") << kind << "\":[";
        first = false;
        for (std::size_t i = 0; i < ids.size(); ++i) out << (i ? ",\"" : "\"") << ids[i] << '"';
        out << ']';
    }
    out << "},\"noteCount\":" << notes;
    if (result.solo_changed) out << ",\"soloChanged\":true";
    write_missing_sounds(out, result);
    if (names) {
        out << ",\"names\":";
        write_batch_names(out, *names);
    }
    out << '}';
}

void write_audio_asset(std::ostream& out, const AudioAsset& asset) {
    const auto& media = asset.metadata;
    constexpr std::string_view statuses[]{"available", "missing", "corrupt", "resource-limit"};
    out << "{\"id\":\"" << asset.id.value << "\",\"name\":" << std::quoted(asset.name)
        << ",\"digest\":" << std::quoted(media.digest) << ",\"mediaType\":" << std::quoted(media.media_type)
        << ",\"bytes\":" << media.bytes << ",\"sampleRateHz\":" << media.rate << ",\"channels\":" << media.channels
        << ",\"frames\":" << media.frames << ",\"availability\":"
        << std::quoted(statuses[static_cast<std::size_t>(asset.availability())]) << ",\"levels\":";
    if (asset.content) write_levels(out, measure_levels(*asset.content, 0, media.frames));
    else out << "null";
    out << ",\"tempo\":";
    if (asset.tempo)
        out << "{\"milliBpm\":" << asset.tempo->milli_bpm << ",\"firstBeatFrame\":" << asset.tempo->first_beat
            << ",\"beatsPerBar\":" << asset.tempo->beats_per_bar << '}';
    else out << "null";
    out << '}';
}

void write_item_levels(std::ostream& out, const Project& project, const AudioRegion& region) {
    const auto* asset = find_asset(project, region.asset);
    if (!asset || !asset->content) {
        out << "null";
        return;
    }
    const auto levels = measure_levels(*asset->content, region.offset, region.frames);
    write_levels(out, levels, normalization_take_gain(levels.peak));
}

void write_project_item_levels(std::ostream& out, const Project& project) {
    out << "{\"items\":[";
    bool first = true;
    for (const auto& track : project.tracks)
        for (const auto& region : track.regions) {
            if (!first) out << ',';
            first = false;
            out << "{\"track\":\"" << track.id.value << "\",\"region\":\"" << region.id.value << "\",\"levels\":";
            write_item_levels(out, project, region);
            out << '}';
        }
    out << "]}";
}

namespace {
void write_value(std::ostream& stream, const ParameterValue& value) {
    if (const auto* boolean = std::get_if<bool>(&value)) stream << (*boolean ? "true" : "false");
    else stream << encode_parameter(value).substr(2);
}
}

void write_device_tags(std::ostream& out, const DeviceTags& tags, const SettingsMark& now) {
    const auto write = [&](std::string_view key, std::string_view text, const DeviceTag& tag) {
        if (tag.text.empty()) return;
        out << ",\"" << key << "\":{\"" << text << "\":" << json_quote(tag.text) << ",\"current\":" << (tag.mark == now ? "true" : "false");
        if (tag.mark != now) out << ",\"changed\":\"" << (tag.mark.hidden != now.hidden ? "hidden" : "readable") << '"';
        out << '}';
    };
    write("label", "text", tags.label);
    write("preset", "name", tags.preset);
}

DeviceView find_device(const Project& project, const DeviceCatalog& devices, std::uint64_t channel, std::uint64_t slot) {
    const auto find = [](const auto& list, std::uint64_t value) -> const auto& {
        const auto at = std::ranges::find_if(list, [&](const auto& item) { return item.id.value == value; });
        if (at == list.end()) throw Error(ErrorCode::missing, "The device does not exist");
        return *at;
    };
    DeviceView view;
    if (slot == 0) {
        const auto& track = find(project.tracks, channel);
        view.stored = track.instrument;
        view.tags = track.instrument_tags;
        view.effective = devices.effective(view.stored);
        view.provider = devices.resolve(view.effective);
    } else {
        const auto& chain = channel == 0 ? project.master_inserts
            : std::ranges::any_of(project.groups, [&](const auto& group) { return group.id.value == channel; })
            ? find(project.groups, channel).inserts : find(project.tracks, channel).inserts;
        const auto& insert = find(chain, slot);
        if (insert.state.type.empty()) throw Error(ErrorCode::invalid, "This insert has no device parameters");
        view.stored = insert.state;
        view.tags = insert.tags;
        view.effective = devices.effective_effect(view.stored);
        view.provider = devices.processor_effect(view.effective.type);
    }
    if (!view.provider) throw Error(ErrorCode::missing, "The device provider is unavailable");
    if (!view.tags.empty()) view.mark = settings_mark(view.stored);
    return view;
}

void write_device_query(std::ostream& out, const Project& project, const DeviceCatalog& devices, std::uint64_t channel,
                        std::uint64_t slot, std::string_view id, std::string_view encoded,
                        const std::function<void(const DeviceOperation&)>& admit) {
    const auto device = find_device(project, devices, channel, slot);
    const auto& state = device.effective;
    const auto* provider = device.provider;
    const auto& operation = provider_operation(*provider, id);
    if (operation.kind != DeviceOperationKind::query)
        throw Error(ErrorCode::invalid, "Mutations run through devices.invoke or inserts.invoke");
    const auto arguments = decode_operation_arguments(operation, encoded);
    if (admit) admit(operation);
    const auto audio = operation.reads_audio ? resolve_device_audio(project, *provider, state) : std::vector<ResolvedAudioAsset>{};
    const auto results = run_query(*provider, operation, {state, audio, arguments});
    out << "{\"operation\":" << std::quoted(operation.id) << ",\"results\":{";
    for (std::size_t i = 0; i < results.size(); ++i) {
        out << (i ? "," : "") << std::quoted(results[i].id) << ':';
        write_value(out, results[i].value);
    }
    out << "}}";
}

namespace {

int parse_key_tonic(std::string_view text) {
    if (text.empty() || text.size() > 2) throw Error(ErrorCode::invalid, "Key must be a note name from C to B (with optional # or b)");
    const auto upper = [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; };
    int base = -1;
    switch (upper(text[0])) {
    case 'C': base = 0; break;
    case 'D': base = 2; break;
    case 'E': base = 4; break;
    case 'F': base = 5; break;
    case 'G': base = 7; break;
    case 'A': base = 9; break;
    case 'B': base = 11; break;
    default: throw Error(ErrorCode::invalid, "Key must be a note name from C to B (with optional # or b)");
    }
    if (text.size() == 2) {
        if (text[1] == '#') base = (base + 1) % 12;
        else if (text[1] == 'b' || text[1] == 'B') base = (base + 11) % 12;
        else throw Error(ErrorCode::invalid, "Key must be a note name from C to B (with optional # or b)");
    }
    return base;
}

unsigned scale_pitch_mask(int tonic, std::string_view scale, std::string_view& canonical) {
    constexpr std::array major_steps{0, 2, 4, 5, 7, 9, 11};
    constexpr std::array minor_steps{0, 2, 3, 5, 7, 8, 10};
    constexpr std::array harmonic_minor_steps{0, 2, 3, 5, 7, 8, 11};
    std::span<const int> steps;
    if (scale == "major") steps = major_steps, canonical = "major";
    else if (scale == "minor") steps = minor_steps, canonical = "minor";
    else if (scale == "harmonic-minor") steps = harmonic_minor_steps, canonical = "harmonic-minor";
    else throw Error(ErrorCode::invalid, "Scale must be major, minor or harmonic-minor");
    unsigned mask = 0;
    for (const int step : steps) mask |= 1u << ((tonic + step) % 12);
    return mask;
}

std::string midi_note_name(int midi) {
    constexpr std::array<const char*, 12> pitch_names{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const int pc = ((midi % 12) + 12) % 12;
    const int octave = (midi >= 0 ? midi / 12 : (midi - 11) / 12) - 1;
    return std::string(pitch_names[static_cast<std::size_t>(pc)]) + std::to_string(octave);
}

} // namespace

void write_notes_outside_key(std::ostream& out, const Project& project, const DeviceCatalog& devices, TrackId track_id,
                             std::string_view key, std::string_view scale, std::size_t offset, std::size_t limit,
                             const std::function<void(bool reads_audio)>& admit) {
    constexpr std::array<const char*, 12> tonic_names{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (limit == 0 || limit > device_page_limit)
        throw Error(ErrorCode::limit, "Pages contain between 1 and " + std::to_string(device_page_limit) + " notes");
    const auto found_track = std::ranges::find(project.tracks, track_id, &Track::id);
    if (found_track == project.tracks.end()) throw Error(ErrorCode::missing, "Track does not exist");
    const Track* track = &*found_track;
    const int tonic = parse_key_tonic(key);
    std::string_view canonical_scale;
    const unsigned mask = scale_pitch_mask(tonic, scale, canonical_scale);
    const std::string key_label = std::string(tonic_names[static_cast<std::size_t>(tonic)]) + " " + std::string(canonical_scale);

    PitchMapping mapping{};
    if (audio_only(track->instrument)) {
        mapping.reason = "Audio-only track has no instrument";
    } else {
        const auto* provider = devices.resolve(track->instrument);
        if (!provider) throw Error(ErrorCode::missing, "The device provider is unavailable");
        const auto effective = devices.effective(track->instrument);
        if (provider->pitch_mapping) {
            const bool reads_audio = !provider->audio_bindings.empty();
            if (admit) admit(reads_audio);
            const auto audio = reads_audio ? available_device_audio(project, *provider, effective) : std::vector<ResolvedAudioAsset>{};
            mapping = provider->pitch_mapping(effective, audio);
        } else if (provider->written_pitch && provider->written_pitch(effective)) {
            mapping = {true, true, 0.0, false, {}};
        } else {
            mapping.reason = "This instrument does not declare a fixed pitch mapping for its current settings";
        }
    }

    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << "{\"track\":\"" << track->id.value << "\",\"key\":" << json_quote(key_label)
         << ",\"tonic\":" << tonic << ",\"scale\":" << json_quote(canonical_scale)
         << ",\"mapped\":" << (mapping.fixed ? "true" : "false");
    if (!mapping.fixed) {
        text << ",\"reason\":" << json_quote(mapping.reason)
             << ",\"checkedNotes\":0,\"total\":0,\"offset\":0,\"nextOffset\":null,\"items\":[]}";
        out << text.str();
        return;
    }

    struct OccurredNote {
        std::int64_t position, duration;
        bool from_pattern;
        std::uint64_t container_id, note_id;
        unsigned written;
    };
    std::vector<OccurredNote> all_notes;
    for (const auto& clip : track->clips) {
        const auto* source = find_source(project, clip.source);
        if (!source) continue;
        for (const auto& entry : source->notes) {
            if (entry.data.start.value >= clip.length.value) continue;
            const auto dur = std::min(entry.data.duration.value, clip.length.value - entry.data.start.value);
            all_notes.push_back({clip.start.value + entry.data.start.value, dur, false, clip.id.value, entry.id.value, entry.data.pitch});
        }
    }
    for (const auto& placement : project.pattern_placements) {
        const auto* pattern = find_pattern(project, placement.pattern);
        if (!pattern) continue;
        for (const auto& lane : pattern->lanes) {
            if (lane.track != track->id) continue;
            const auto* source = find_source(project, lane.source);
            if (!source) continue;
            for (const auto& entry : source->notes) {
                if (entry.data.start.value >= pattern->length.value) continue;
                const auto dur = std::min(entry.data.duration.value, pattern->length.value - entry.data.start.value);
                all_notes.push_back({placement.start.value + entry.data.start.value, dur, true, placement.id.value, entry.id.value, entry.data.pitch});
            }
        }
    }
    std::ranges::stable_sort(all_notes, [](const OccurredNote& a, const OccurredNote& b) {
        return std::tie(a.position, a.container_id, a.note_id) < std::tie(b.position, b.container_id, b.note_id);
    });

    struct Outside {
        OccurredNote note;
        int heard_note, heard_cents;
    };
    std::vector<Outside> outside;
    for (const auto& entry : all_notes) {
        const double exact = mapping.follows_keyboard ? static_cast<double>(entry.written) + mapping.semitones : mapping.semitones;
        const int heard = static_cast<int>(std::lround(exact));
        const int cents = static_cast<int>(std::lround((exact - static_cast<double>(heard)) * 100.0));
        const int pc = ((heard % 12) + 12) % 12;
        if ((mask >> pc & 1u) == 0) outside.push_back({entry, heard, cents});
    }

    const auto rounded_semitones = std::round(mapping.semitones * 100.0) / 100.0;
    const auto first = std::min(offset, outside.size());
    const auto last = std::min(outside.size(), first + limit);
    const MeterIndex meters(project.meters);
    text << ",\"followsKeyboard\":" << (mapping.follows_keyboard ? "true" : "false")
         << ",\"semitonesOffset\":" << rounded_semitones
         << ",\"uncertain\":" << (mapping.uncertain ? "true" : "false")
         << ",\"checkedNotes\":" << all_notes.size()
         << ",\"total\":" << outside.size()
         << ",\"offset\":" << first << ",\"nextOffset\":";
    if (last < outside.size()) text << last;
    else text << "null";
    text << ",\"items\":[";
    for (std::size_t i = first; i < last; ++i) {
        const auto& item = outside[i];
        const auto pos = meters.position(Tick{item.note.position});
        text << (i > first ? "," : "")
             << "{\"positionTicks\":" << item.note.position
             << ",\"bar\":" << pos.bar
             << ",\"beat\":" << pos.beat
             << ",\"beatTick\":" << pos.beat_tick
             << ",\"durationTicks\":" << item.note.duration
             << ",\"sourceKind\":" << (item.note.from_pattern ? "\"pattern\"" : "\"clip\"")
             << ",\"containerId\":\"" << item.note.container_id << "\""
             << ",\"noteId\":\"" << item.note.note_id << "\""
             << ",\"writtenNote\":" << item.note.written
             << ",\"writtenName\":" << json_quote(midi_note_name(static_cast<int>(item.note.written)))
             << ",\"heardNote\":" << item.heard_note
             << ",\"heardName\":" << json_quote(midi_note_name(item.heard_note))
             << ",\"heardCents\":" << item.heard_cents << '}';
    }
    text << "]}";
    out << text.str();
}

namespace {
std::string choice_group(const ParameterChoice& choice) {
    if (choice.group.empty()) return {};
    std::ostringstream text;
    text << ",\"group\":" << std::quoted(choice.group);
    return text.str();
}

void write_parameter(std::ostream& stream, const InstrumentProvider& provider, const ParameterDescriptor& parameter, bool effect) {
    constexpr std::string_view kinds[]{"boolean", "integer", "continuous", "choice"};
    stream << "{\"id\":" << std::quoted(parameter.id) << ",\"label\":" << std::quoted(parameter.label)
        << ",\"type\":" << std::quoted(kinds[static_cast<std::size_t>(parameter.kind)])
        << ",\"unit\":" << std::quoted(parameter.unit) << ",\"minimum\":" << parameter.minimum
        << ",\"maximum\":" << parameter.maximum << ",\"step\":" << parameter.step << ",\"default\":";
    write_value(stream, parameter.initial);
    if (!parameter.binding.empty()) stream << ",\"binding\":" << std::quoted(parameter.binding);
    if (!parameter.group.empty()) stream << ",\"group\":" << std::quoted(parameter.group);
    // DEVICE-001 (ADR-039): semantics, published rules and automation capability.
    if (!parameter.description.empty()) stream << ",\"description\":" << std::quoted(parameter.description);
    if (parameter.scale != ParameterScale::normalized)
        stream << ",\"scale\":\"" << (parameter.scale == ParameterScale::logarithmic ? "logarithmic"
                                        : parameter.scale == ParameterScale::quadratic ? "quadratic" : "linear") << '"';
    if (!parameter.active_when.empty()) {
        stream << ",\"activeWhen\":[";
        for (std::size_t i = 0; i < parameter.active_when.size(); ++i) {
            const auto& condition = parameter.active_when[i];
            stream << (i ? "," : "") << "{\"parameter\":" << std::quoted(condition.parameter) << ",\"values\":[";
            for (std::size_t j = 0; j < condition.values.size(); ++j) stream << (j ? "," : "") << condition.values[j];
            stream << "]}";
        }
        stream << ']';
    }
    if (!parameter.constraints.empty()) {
        constexpr std::string_view relations[]{"less", "lessOrEqual", "greater", "greaterOrEqual"};
        stream << ",\"constraints\":[";
        for (std::size_t i = 0; i < parameter.constraints.size(); ++i) {
            const auto& constraint = parameter.constraints[i];
            stream << (i ? "," : "") << "{\"relation\":\"" << relations[static_cast<std::size_t>(constraint.relation)]
                   << "\",\"parameter\":" << std::quoted(constraint.parameter) << '}';
        }
        stream << ']';
    }
    // The device type's `automation` entry states the encoding and limits once.
    stream << ",\"automatable\":"
           << ((effect ? parameter.kind == ParameterKind::continuous && parameter.automatable
                       : automatable_instrument_parameter(provider, parameter)) ? "true" : "false");
    if (parameter.restarts) stream << ",\"restarts\":true";
    if (!effect && automatable_instrument_parameter(provider, parameter))
        stream << ",\"follows\":\""
               << (provider.create_processor || parameter.response != ParameterResponse::note ? "sounding-notes" : "note-start") << '"';
    stream << ",\"choices\":[";
    bool first_choice = true;
    for (const auto& choice : parameter.choices) {
        if (!first_choice) stream << ',';
        first_choice = false;
        stream << "{\"value\":" << choice.value << ",\"label\":" << std::quoted(choice.label) << choice_group(choice) << '}';
    }
    stream << "]}";
}

void write_operations(std::ostream& stream, const InstrumentProvider& provider, bool effect) {
    if (provider.operations.empty()) return;
    // API-010 (ADR-036): provider-declared operations, invoked through devices.invoke, inserts.invoke or the
    // generic device query. Fields use the parameter vocabulary.
    constexpr std::string_view kinds[]{"boolean", "integer", "continuous", "choice"};
    const auto fields = [&](std::span<const ParameterDescriptor> list) {
        stream << '[';
        for (std::size_t i = 0; i < list.size(); ++i) {
            const auto& field = list[i];
            stream << (i ? "," : "") << "{\"id\":" << std::quoted(field.id) << ",\"label\":" << std::quoted(field.label)
                   << ",\"type\":" << std::quoted(kinds[static_cast<std::size_t>(field.kind)])
                   << ",\"unit\":" << std::quoted(field.unit) << ",\"minimum\":" << field.minimum
                   << ",\"maximum\":" << field.maximum << ",\"step\":" << field.step << ",\"default\":";
            write_value(stream, field.initial);
            if (!field.description.empty()) stream << ",\"description\":" << std::quoted(field.description);
            stream << ",\"choices\":[";
            for (std::size_t j = 0; j < field.choices.size(); ++j)
                stream << (j ? "," : "") << "{\"value\":" << field.choices[j].value << ",\"label\":" << std::quoted(field.choices[j].label) << choice_group(field.choices[j]) << '}';
            stream << "]}";
        }
        stream << ']';
    };
    stream << ",\"operations\":[";
    for (std::size_t i = 0; i < provider.operations.size(); ++i) {
        const auto& operation = provider.operations[i];
        const bool mutation = operation.kind == DeviceOperationKind::mutation;
        stream << (i ? "," : "") << "{\"id\":" << std::quoted(operation.id)
               << ",\"name\":" << std::quoted("device:" + std::string(provider.id) + '/' + std::string(operation.id))
               << ",\"label\":" << std::quoted(operation.label) << ",\"description\":" << std::quoted(operation.description)
               << ",\"kind\":\"" << (mutation ? "mutation" : "query") << "\",\"invoke\":\""
               << (mutation ? (effect ? "inserts.invoke" : "devices.invoke") : "devices.query") << '"'
               << ",\"readsAudio\":" << (operation.reads_audio ? "true" : "false");
        if (!operation.preconditions.empty()) stream << ",\"preconditions\":" << std::quoted(operation.preconditions);
        stream << ",\"arguments\":";
        fields(operation.arguments);
        if (!mutation) {
            stream << ",\"results\":";
            fields(operation.results);
        }
        stream << '}';
    }
    stream << ']';
}
}

namespace {
void write_audio_bindings(std::ostream& stream, const DeviceState& state) {
    stream << ",\"audioBindings\":{";
    for (std::size_t i = 0; i < state.audio_bindings.size(); ++i)
        stream << (i ? "," : "") << std::quoted(state.audio_bindings[i].id) << ":\"" << state.audio_bindings[i].asset.value << '"';
    stream << '}';
}
}

void write_effect_state(std::ostream& stream, const DeviceState& state, bool audio) {
    stream << "{\"deviceType\":" << std::quoted(state.type) << ",\"schema\":" << state.schema
           << ",\"opaqueBytes\":" << state.opaque.size() << ",\"parameters\":{";
    bool first = true;
    for (const auto& parameter : state.parameters) {
        if (!first) stream << ',';
        first = false;
        stream << std::quoted(parameter.id) << ':';
        write_value(stream, parameter.value);
    }
    stream << '}';
    if (audio || !state.audio_bindings.empty()) write_audio_bindings(stream, state);
    stream << '}';
}

namespace {
void write_kernel_effect(std::ostream& stream, const EffectProvider& effect, bool describe) {
    stream << "{\"id\":" << std::quoted(effect.id) << ",\"name\":" << std::quoted(effect.name);
    if (describe) stream << ",\"role\":\"effect\"";
    stream << ",\"kind\":\"kernel\",\"control\":" << std::quoted(effect.control) << ",\"minimum\":" << effect.minimum
           << ",\"maximum\":" << effect.maximum << ",\"default\":" << effect.initial;
    if (describe) stream << ",\"parameters\":[]";
    stream << '}';
}

// What devices.bind-audio and inserts.bind-audio can assign.
void write_binding_types(std::ostream& stream, const InstrumentProvider& provider) {
    stream << ",\"audioBindings\":[";
    for (std::size_t i = 0; i < provider.audio_bindings.size(); ++i) {
        const auto& binding = provider.audio_bindings[i];
        stream << (i ? "," : "") << "{\"id\":" << std::quoted(binding.id) << ",\"label\":" << std::quoted(binding.label)
               << ",\"category\":\"audio-asset\",\"required\":" << (binding.required ? "true" : "false")
               << ",\"maxChannels\":" << binding.max_channels << ",\"maxItems\":1";
        if (!binding.level.empty()) stream << ",\"level\":" << std::quoted(binding.level);
        stream << '}';
    }
    stream << ']';
}

// One instrument or processor effect. `contents` writes its parameters and operations, or what stands in for them.
template<class Contents>
void write_device_type(std::ostream& stream, const ListedDevice& device, bool include_audio, Contents contents) {
    const auto& provider = *device.provider;
    stream << "{\"id\":" << std::quoted(provider.id) << ",\"name\":" << std::quoted(provider.name);
    if (device.effect) stream << ",\"kind\":\"processor\"";
    stream << ",\"schema\":" << provider.schema;
    if (!device.effect)
        stream << ",\"category\":\"instrument\",\"events\":\"midi-notes\",\"outputs\":"
               << (provider.create_processor ? 2u : provider.outputs) << ",\"available\":true";
    if (!provider.publisher.empty()) stream << ",\"publisher\":" << std::quoted(provider.publisher);
    if (!provider.version.empty()) stream << ",\"version\":" << std::quoted(provider.version);
    if (!provider.fingerprint.empty()) stream << ",\"fingerprint\":" << std::quoted(provider.fingerprint);
    contents();
    if (device.effect) {
        if (provider.key_input)
            stream << ",\"keyInput\":{\"operation\":\"inserts.set-key\",\"source\":\"track or group, 0 for none\","
                      "\"pre\":\"1 before the source's fader and mute, 0 after them\"}";
        if (provider.note_input)
            stream << ",\"noteInput\":{\"operation\":\"inserts.set-notes\",\"source\":\"track whose notes play the effect, muted or not, "
                      "0 for the effect's own track\"}";
        if (include_audio && !provider.audio_bindings.empty()) write_binding_types(stream, provider);
        if (!provider.readings.empty()) {
            stream << ",\"readings\":[";
            for (std::size_t i = 0; i < provider.readings.size(); ++i) {
                const auto& reading = provider.readings[i];
                stream << (i ? "," : "") << "{\"id\":" << std::quoted(reading.id) << ",\"label\":" << std::quoted(reading.label)
                       << ",\"unit\":" << std::quoted(reading.unit) << ",\"minimum\":" << reading.minimum
                       << ",\"maximum\":" << reading.maximum;
                if (!reading.description.empty()) stream << ",\"description\":" << std::quoted(reading.description);
                stream << '}';
            }
            stream << ']';
        }
        if (!provider.signals.empty()) {
            // Runtime observation reports the third-octave levels of each signal, from 20 Hz to 20 kHz (ADR-072).
            stream << ",\"signals\":[";
            for (std::size_t i = 0; i < provider.signals.size(); ++i) {
                const auto& signal = provider.signals[i];
                stream << (i ? "," : "") << "{\"id\":" << std::quoted(signal.id) << ",\"label\":" << std::quoted(signal.label);
                if (!signal.description.empty()) stream << ",\"description\":" << std::quoted(signal.description);
                stream << '}';
            }
            stream << ']';
        }
        stream << ",\"automation\":{\"operation\":\"automation.set\","
                  "\"operations\":[\"automation.set\",\"automation.add-points\",\"automation.replace-range\",\"automation.remove-range\"],"
                  "\"rate\":\"" << (provider.timed_parameters ? "32 frames" : "block") << "\",\"encoding\":"
                  "\"thousandths of the unit from minimum to maximum where the parameter has a scale, "
                  "otherwise millionths 0..1000000 of the range; points move along the scale\",\"limits\":"
                  "\"continuous parameters the provider marks automatable\"}}";
        return;
    }
    if (const auto& support = provider.from_audio)
        stream << ",\"fromAudioItem\":{\"operation\":\"tracks.add-from-item\",\"query\":\"instrument_from_item\",\"slices\":"
               << (support->slices ? "true" : "false") << '}';
    // ADR-058: lanes on the track, and the MIDI controls of sources this instrument follows.
    stream << ",\"automation\":{\"operation\":\"automation.set\",\"slot\":\"0\",\"parameter\":\"instrument:PARAMETER\","
              "\"encoding\":\"thousandths of the unit from minimum to maximum where the parameter has a scale, "
              "otherwise millionths 0..1000000 of the range\"},\"midiControls\":";
    if (provider.create_processor)
        stream << "{\"operation\":\"sources.set-control\",\"controls\":[\"pitch-bend\",\"pressure\",\"cc0..cc119\"],"
                  "\"note\":\"sent to the instrument, which decides what they do\"}";
    else if (provider.modulation)
        stream << "{\"operation\":\"sources.set-control\",\"controls\":[\"pitch-bend\",\"cc7\",\"cc11\",\"cc64\"],"
                  "\"note\":\"pitch bend over the bend range parameter, volume, expression and sustain pedal\"}";
    else stream << "{\"controls\":[]}";
    if (include_audio) {
        stream << ",\"postNoteSeconds\":" << provider.post_note_seconds;
        write_binding_types(stream, provider);
    }
    stream << '}';
}

// Bytes this JSON can take once a gateway writes it again with spaces after separators and \\u escapes.
std::size_t wire_cost(std::string_view json) {
    std::size_t bytes = 0;
    for (const char c : json) bytes += static_cast<unsigned char>(c) >= 0x80 ? 3 : c == ',' || c == ':' ? 2 : 1;
    return bytes;
}

std::vector<ListedDevice> listed_instruments(const DeviceCatalog& devices, bool include_audio) {
    std::vector<ListedDevice> listed;
    for (const auto* provider : devices.instruments())
        if (include_audio || provider->audio_bindings.empty()) listed.push_back({provider, false});
    return listed;
}

// Every device is always listed. When the full descriptions exceed the budget, the largest devices keep only their
// parameter count, so the result does not depend on loading order. write_device_description returns the rest.
std::vector<std::string> device_rows(std::span<const ListedDevice> devices, bool include_audio, std::size_t budget) {
    std::vector<std::string> rows, brief;
    std::size_t total = 0;
    for (const auto& device : devices) {
        std::ostringstream row;
        write_device_type(row, device, include_audio, [&] {
            row << ",\"parameters\":[";
            for (std::size_t i = 0; i < device.provider->parameters.size(); ++i) {
                if (i) row << ',';
                write_parameter(row, *device.provider, device.provider->parameters[i], device.effect);
            }
            row << ']';
            write_operations(row, *device.provider, device.effect);
        });
        rows.push_back(std::move(row).str());
        total += wire_cost(rows.back()) + 2;
    }
    if (total <= budget) return rows;
    struct Extra { std::size_t bytes, index; };
    std::vector<Extra> extras;
    total = 0;
    for (std::size_t i = 0; i < devices.size(); ++i) {
        const auto& provider = *devices[i].provider;
        std::ostringstream row;
        write_device_type(row, devices[i], include_audio, [&] {
            row << ",\"parameterCount\":" << provider.parameters.size() << ",\"operationCount\":" << provider.operations.size()
                << ",\"parametersOmitted\":true";
        });
        brief.push_back(std::move(row).str());
        const auto full = wire_cost(rows[i]), least = wire_cost(brief.back());
        total += least + 2;
        extras.push_back({full > least ? full - least : 0, i});
    }
    std::ranges::stable_sort(extras, {}, &Extra::bytes);
    for (const auto& extra : extras) {
        if (total + extra.bytes <= budget) total += extra.bytes;
        else rows[extra.index] = std::move(brief[extra.index]);
    }
    return rows;
}

}

void write_instrument_types(std::ostream& stream, const DeviceCatalog& devices, bool historical, bool include_audio,
                            std::size_t device_budget) {
    if (historical) {
        legacy::write_instruments(stream, devices);
        return;
    }
    const auto rows = device_rows(listed_instruments(devices, include_audio), include_audio, device_budget);
    stream << '[';
    for (std::size_t i = 0; i < rows.size(); ++i) stream << (i ? "," : "") << rows[i];
    stream << ']';
}

void write_device_description(std::ostream& stream, const DeviceCatalog& devices, std::string_view type,
                              std::size_t offset, std::size_t limit, std::string_view filter) {
    if (limit == 0 || limit > device_page_limit) throw Error(ErrorCode::invalid, "Invalid page range");
    const auto* instrument = devices.find(type);
    const ListedDevice device{instrument ? instrument : devices.processor_effect(type), !instrument};
    std::vector<const ParameterDescriptor*> matching;
    if (device.provider) {
        for (const auto& parameter : device.provider->parameters)
            if (contains_text(parameter.id, filter) || contains_text(parameter.label, filter)) matching.push_back(&parameter);
    } else if (!devices.effect(type)) {
        throw Error(ErrorCode::missing, "No loaded device has this type");
    }
    if (offset > matching.size()) throw Error(ErrorCode::invalid, "Invalid page range");
    auto next = offset;
    stream << "{\"device\":";
    if (!device.provider) write_kernel_effect(stream, *devices.effect(type), true);
    else write_device_type(stream, device, true, [&] {
        stream << ",\"role\":\"" << (device.effect ? "effect" : "instrument") << "\",\"parameters\":[";
        // Long labels and choices end a page early. Admission keeps any single parameter below this size.
        std::size_t bytes = 0;
        for (; next < matching.size() && next - offset < limit; ++next) {
            std::ostringstream parameter;
            write_parameter(parameter, *device.provider, *matching[next], device.effect);
            const auto text = std::move(parameter).str();
            bytes += wire_cost(text) + 2;
            if (next != offset && bytes > device_page_bytes) break;
            stream << (next == offset ? "" : ",") << text;
        }
        stream << ']';
        write_operations(stream, *device.provider, device.effect);
    });
    stream << ",\"total\":" << matching.size() << ",\"offset\":" << offset << ",\"nextOffset\":";
    if (next < matching.size()) stream << next;
    else stream << "null";
    stream << '}';
}

void write_device_values(std::ostream& stream, const DeviceView& device, std::span<const ParameterDisplay> displays,
                         std::size_t offset, std::size_t limit, std::string_view filter) {
    if (limit == 0 || limit > device_page_limit) throw Error(ErrorCode::invalid, "Invalid page range");
    const auto& parameters = device.provider->parameters;
    if (!displays.empty() && displays.size() != parameters.size())
        throw Error(ErrorCode::format, "The device described other parameters");
    std::vector<std::size_t> matching;
    for (std::size_t i = 0; i < parameters.size(); ++i)
        if (contains_text(parameters[i].id, filter) || contains_text(parameters[i].label, filter)) matching.push_back(i);
    if (offset > matching.size()) throw Error(ErrorCode::invalid, "Invalid page range");
    const auto end = offset + std::min(limit, matching.size() - offset);
    // Sparse parameters override a state that only the device itself understands.
    const bool hidden = device.provider->sparse_parameters;
    stream << "{\"deviceType\":" << std::quoted(device.effective.type) << ",\"hiddenSettings\":" << (hidden ? "true" : "false");
    if (hidden)
        stream << ",\"hiddenSettingsNote\":\"This plug-in also keeps settings that KJ cannot read, such as a file it loaded. "
                  "Read its label, or ask the musician. Do not guess.\"";
    write_device_tags(stream, device.tags, device.mark);
    stream << ",\"items\":[";
    for (auto at = offset; at < end; ++at) {
        const auto& parameter = parameters[matching[at]];
        const auto* own = device_value(device.effective, parameter.id);
        const bool stored = device_value(device.stored, parameter.id) != nullptr;
        ParameterDisplay shown;
        if (displays.empty()) {
            shown.value = own ? *own : parameter.initial;
            shown.text = parameter_text(parameter, shown.value);
            shown.default_text = parameter_text(parameter, parameter.initial);
            shown.unit = parameter.unit;
        } else shown = displays[matching[at]];
        stream << (at == offset ? "" : ",") << "{\"id\":" << std::quoted(parameter.id) << ",\"label\":" << std::quoted(parameter.label)
               << ",\"value\":";
        write_value(stream, shown.value);
        stream << ",\"text\":" << std::quoted(shown.text) << ",\"unit\":" << std::quoted(shown.unit) << ",\"defaultText\":"
               << std::quoted(shown.default_text) << ",\"source\":\""
               << (stored ? "explicit" : device.provider->sparse_parameters ? "preset" : "default") << "\"}";
    }
    stream << "],\"total\":" << matching.size() << ",\"offset\":" << offset << ",\"nextOffset\":";
    if (end < matching.size()) stream << end;
    else stream << "null";
    stream << '}';
}

std::size_t device_parameter_index(const InstrumentProvider& provider, std::string_view id) {
    const auto found = std::ranges::find(provider.parameters, id, &ParameterDescriptor::id);
    if (found == provider.parameters.end()) throw Error(ErrorCode::invalid, "The device has no parameter with this ID");
    return static_cast<std::size_t>(found - provider.parameters.begin());
}

void write_device_match(std::ostream& stream, const DeviceView& device, std::size_t index, std::string_view text,
                        const ParameterMatch* match) {
    const auto& parameter = device.provider->parameters[index];
    ParameterMatch found;
    if (match) found = *match;
    else {
        found.value = parameter_from_text(parameter, text);
        found.text = parameter_text(parameter, found.value);
    }
    validate_parameter(parameter, found.value);
    stream << "{\"parameter\":" << std::quoted(parameter.id) << ",\"value\":";
    write_value(stream, found.value);
    stream << ",\"argument\":" << std::quoted(encode_parameter(found.value)) << ",\"text\":" << std::quoted(found.text) << '}';
}

void write_instrument_state(std::ostream& stream, const DeviceCatalog& catalog, const DeviceState& original,
                            bool historical, bool include_audio) {
    const auto available = catalog.resolve(original) != nullptr;
    auto state = original;
    bool usable = available;
    if (available) {
        try { state = catalog.effective(original); }
        catch (const Error&) { usable = false; }
    }
    stream << "{\"type\":";
    if (!historical) stream << std::quoted(state.type);
    else if (const auto ordinal = legacy::legacy_type(catalog, state)) stream << *ordinal;
    else stream << "null";
    stream << ",\"deviceType\":" << std::quoted(state.type) << ",\"schema\":" << state.schema
           << ",\"available\":" << (usable ? "true" : "false")
           << ",\"opaqueBytes\":" << state.opaque.size() << ",\"parameters\":{";
    bool first = true;
    for (const auto& parameter : state.parameters) {
        if (!first) stream << ',';
        first = false;
        stream << std::quoted(parameter.id) << ':';
        write_value(stream, parameter.value);
    }
    stream << '}';
    if (include_audio) write_audio_bindings(stream, state);
    stream << '}';
}

void write_preset(std::ostream& out, const PresetInfo& preset, const DeviceCatalog& devices, bool name_sounds) {
    const auto* provider = preset.effect ? devices.processor_effect(preset.type) : devices.find(preset.type);
    out << "{\"id\":\"" << preset.id << "\",\"name\":" << json_quote(preset.name) << ",\"deviceType\":" << json_quote(preset.type)
        << ",\"kind\":\"" << (preset.effect ? "effect" : "instrument") << "\",\"schema\":" << preset.schema
        << ",\"createdUnixMs\":" << preset.created << ",\"parameters\":" << preset.parameters
        << ",\"opaqueBytes\":" << preset.opaque_bytes
        << ",\"deviceLoaded\":" << (provider ? "true" : "false")
        << ",\"otherBuild\":" << (provider && provider->fingerprint != preset.build ? "true" : "false")
        << ",\"keepsSound\":" << (preset.sounds.empty() ? "false" : "true");
    if (name_sounds) {
        out << ",\"sounds\":[";
        for (std::size_t i = 0; i < preset.sounds.size(); ++i)
            out << (i ? "," : "") << "{\"binding\":" << json_quote(preset.sounds[i].binding) << ",\"sound\":\"" << preset.sounds[i].sound
                << "\",\"name\":" << json_quote(preset.sounds[i].name) << '}';
        out << ']';
    }
    out << '}';
}

void write_preset_page(std::ostream& out, std::span<const PresetInfo> presets, const DeviceCatalog& devices, std::string_view type, std::uint64_t offset, std::size_t limit, bool name_sounds) {
    std::uint64_t total{}, written{};
    out << "{\"items\":[";
    for (const auto& preset : presets) {
        if (!type.empty() && preset.type != type) continue;
        if (total++ < offset || written == limit) continue;
        if (written++) out << ',';
        write_preset(out, preset, devices, name_sounds);
    }
    out << "],\"total\":" << total << ",\"offset\":" << offset << ",\"nextOffset\":";
    if (written && offset + written < total) out << offset + written;
    else out << "null";
    out << '}';
}

} // namespace kj
