#include "script_listening.hpp"

#include <kj/listening.hpp>
#include <kj/processor_domain.hpp>
#include <kj/records.hpp>
#include <kj/render.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <initializer_list>
#include <optional>
#include <sstream>

namespace kj::script {
namespace {

// The fields of one call. Every value comes from the script and is checked.
class Fields {
public:
    Fields(const char* function, const Record& fields, std::initializer_list<std::string_view> known) : function_(function), fields_(fields) {
        for (const auto& [name, value] : fields)
            if (std::ranges::find(known, name) == known.end()) {
                std::string names;
                for (const auto item : known) names += (names.empty() ? "" : ", ") + std::string(item);
                refuse(name, "one of: " + names, "Unknown field");
            }
    }
    [[noreturn]] void refuse(const std::string& name, std::string expected, const std::string& message) const {
        throw Error(ErrorCode::format, message, {0, function_, name, {}, std::move(expected)});
    }
    const Value* find(std::string_view name) const {
        const auto* value = find_value(fields_, name);
        return value && !std::holds_alternative<std::monostate>(value->data) ? value : nullptr;
    }
    std::optional<std::int64_t> whole(const char* name) const {
        const auto* value = find(name);
        if (!value) return {};
        if (const auto number = whole(*value)) return number;
        refuse(name, "a whole number", "Invalid value");
    }
    static std::optional<std::int64_t> whole(const Value& value) {
        if (const auto* number = std::get_if<std::int64_t>(&value.data)) return *number;
        if (const auto* number = std::get_if<double>(&value.data); number && std::abs(*number) < 9e15 && *number == std::trunc(*number))
            return static_cast<std::int64_t>(*number);
        return {};
    }
    bool flag(const char* name) const {
        const auto* value = find(name);
        if (!value) return false;
        if (const auto* set = std::get_if<bool>(&value->data)) return *set;
        refuse(name, "true or false", "Invalid value");
    }
    std::optional<std::string> text(const char* name) const {
        const auto* value = find(name);
        if (!value) return {};
        if (const auto* item = std::get_if<std::string>(&value->data)) return *item;
        refuse(name, "text", "Invalid value");
    }
    std::vector<TrackId> tracks(const char* name) const {
        const auto* value = find(name);
        if (!value) return {};
        const auto* list = std::get_if<List>(&value->data);
        std::vector<TrackId> result;
        if (list)
            for (const auto& item : *list) {
                auto id = whole(item);
                if (const auto* digits = std::get_if<std::string>(&item.data)) { // An ID as clients write it.
                    try {
                        ::kj::Record record(*digits);
                        id = record.integer<std::int64_t>();
                        record.end();
                    } catch (const Error&) { id.reset(); }
                }
                if (!id || *id <= 0) { list = nullptr; break; }
                result.push_back({static_cast<std::uint64_t>(*id)});
            }
        if (!list || result.empty() || result.size() > listening_table_max_rows)
            refuse(name, "a list of 1 to " + std::to_string(listening_table_max_rows) + " track IDs", "Invalid value");
        return result;
    }
    std::vector<const ListeningAnalyzer*> analyzers(const char* initial) const {
        const auto* value = find("analyzers");
        if (!value) return parse_listening_analyzers(initial);
        if (const auto* names = std::get_if<std::string>(&value->data)) return parse_listening_analyzers(*names);
        std::string names;
        if (const auto* list = std::get_if<List>(&value->data))
            for (const auto& item : *list) {
                const auto* name = std::get_if<std::string>(&item.data);
                if (!name) refuse("analyzers", "a list of analyzer names, or \"all\"", "Invalid value");
                names += (names.empty() ? "" : ",") + *name;
            }
        if (names.empty()) refuse("analyzers", "a list of analyzer names, or \"all\"", "Invalid value");
        return parse_listening_analyzers(names);
    }
    std::optional<TickRange> range(const Project& project) const {
        const auto start = whole("start"), end = whole("end");
        const auto section = text("section");
        if (section) {
            if (start || end) refuse("section", "a section, or start and end", "Choose one range");
            return section_range(project, *section);
        }
        if (start.has_value() != end.has_value()) refuse(start ? "end" : "start", "a tick", "A range needs start and end");
        if (!start) return {};
        if (*start < 0 || *end <= *start) refuse("end", "a tick after start", "Invalid range");
        return TickRange{{*start}, {*end}};
    }

private:
    std::string function_;
    const Record& fields_;
};

Value whole(std::uint64_t number) { return {static_cast<std::int64_t>(number)}; }

Record place(TickRange ticks, std::uint64_t start_frame, std::uint64_t frames, unsigned rate) {
    return {{"startTick", {ticks.start.value}}, {"endTick", {ticks.end.value}}, {"startFrame", whole(start_frame)}, {"frames", whole(frames)},
            {"sampleRateHz", whole(rate)}, {"seconds", {static_cast<double>(frames) / rate}}};
}

// The JSON that every client gets, as a Lua table.
template<class Write> Record measured(Write write) {
    std::ostringstream out;
    out << std::setprecision(10);
    write(out);
    auto value = read_json(out.str());
    return std::move(std::get<Record>(value.data));
}

struct Events {
    Events(bool wanted, const Project& project, unsigned rate, std::uint64_t start) {
        if (!wanted) return;
        tempo.emplace(project.tempos, rate);
        timing.emplace(ListeningEventTiming{&*tempo, start});
    }
    Events(const Events&) = delete;
    Events& operator=(const Events&) = delete;
    const ListeningEventTiming* get() const { return timing ? &*timing : nullptr; }
    std::optional<TempoIndex> tempo;
    std::optional<ListeningEventTiming> timing;
};

// A stopped render ends the run. The run knows whether somebody stopped it or its time was over.
template<class Work> auto until_stopped(const std::stop_token& stop, Work work) {
    const RunAborted aborted{{.code = "script_cancelled", .message = "The script was stopped"}};
    try {
        return work();
    } catch (const AudioCancelled&) {
        throw aborted;
    } catch (const Error&) {
        if (stop.stop_requested()) throw aborted;
        throw;
    }
}

} // namespace

Listener::Listener(const DeviceCatalog& devices, const Hooks& hooks, Report& report) : devices_(devices), hooks_(hooks), report_(report) {}
Listener::~Listener() = default;

void Listener::admit(Listening what) const {
    if (hooks_.admit_listening) hooks_.admit_listening(what);
}

void Listener::count() {
    if (report_.renders == max_renders)
        throw Error(ErrorCode::limit, "A script renders or measures its music at most " + std::to_string(max_renders) + " times");
    ++report_.renders;
}

const Listener::Kept& Listener::kept(std::int64_t id, const char* field) const {
    const auto found = std::ranges::find(kept_, id, &Kept::id);
    if (found != kept_.end()) return *found;
    throw Error(ErrorCode::missing, id > 0 && id <= last_ ? "This render was dropped, because newer ones needed its memory" : "Unknown render",
                {0, "analyze", field, std::to_string(id), "a number that kj.render returned"});
}

List Listener::render(const HeardProject& heard, const Record& given, const std::stop_token& stop) {
    const Fields fields("render", given, {"start", "end", "section", "tracks"});
    admit(Listening::render);
    auto project = heard();
    RenderConfig config{.range = fields.range(*project), .production_stereo = true, .domain = hooks_.domain, .tracks = fields.tracks("tracks")};
    count();
    auto signal = until_stopped(stop, [&] { return std::make_unique<const ReferenceSignal>(render_signal(*project, config, devices_, stop)); });
    Kept item{++last_, std::move(project), std::move(signal), {}};
    const auto& audio = item.signal->audio;
    item.bytes = audio.stereo.size() * sizeof(std::int16_t);
    std::uint64_t total = item.bytes;
    for (const auto& each : kept_) total += each.bytes;
    for (; total > max_render_bytes && !kept_.empty(); kept_.pop_front()) total -= kept_.front().bytes;
    auto description = place(item.signal->ticks, item.signal->start_frame, audio.frame_count(), audio.sample_rate);
    description.emplace_back("render", Value{item.id});
    description.emplace_back("overRangeSamples", whole(item.signal->over_range_samples));
    description.emplace_back("tailFrames", whole(item.signal->effect_tail_frames));
    kept_.push_back(std::move(item));
    return {{last_}, {std::move(description)}};
}

List Listener::analyze(const HeardProject& heard, const Record& given, const std::stop_token& stop) {
    const Fields fields("analyze", given, {"render", "compare", "start", "end", "section", "tracks", "analyzers", "bars", "events"});
    const auto analyzers = fields.analyzers("loudness,bands");
    const bool bars = fields.flag("bars"), events = fields.flag("events");
    admit(Listening::measure);
    const auto id = fields.whole("render"), other = fields.whole("compare");
    if (!id) {
        if (other) fields.refuse("compare", "a render to compare it with", "A comparison needs two renders");
        // Measured while it plays, so a song of any length fits.
        admit(Listening::render);
        const auto project = heard();
        RenderConfig config{.range = fields.range(*project), .production_stereo = true, .domain = hooks_.domain, .tracks = fields.tracks("tracks")};
        count();
        const auto result = until_stopped(stop, [&] { return listen_production(*project, config, devices_, analyzers, bars, stop); });
        const Events timing(events, *project, result.sample_rate, result.start_frame);
        auto answer = place(result.ticks, result.start_frame, result.frames, result.sample_rate);
        std::ranges::move(measured([&](std::ostream& out) { write_listening(out, result.result, result.segments, timing.get()); }), std::back_inserter(answer));
        return {{std::move(answer)}};
    }
    for (const auto* name : {"start", "end", "section", "tracks"})
        if (fields.find(name)) fields.refuse(name, "omitted with render", "A render keeps its range and tracks");
    const auto listen_to = [&](const Kept& item) {
        auto segments = bars ? listening_bars(*item.project, *item.signal) : std::vector<ListeningSegment>{};
        auto result = until_stopped(stop, [&] { return listen(item.signal->audio, analyzers, segments, stop); });
        return std::pair{std::move(segments), std::move(result)};
    };
    const auto& first = kept(*id, "render");
    const auto& signal = *first.signal;
    const Events timing(events, *first.project, signal.audio.sample_rate, signal.start_frame);
    auto answer = place(signal.ticks, signal.start_frame, signal.audio.frame_count(), signal.audio.sample_rate);
    const auto [segments, result] = listen_to(first);
    if (!other) {
        std::ranges::move(measured([&](std::ostream& out) { write_listening(out, result, segments, timing.get()); }), std::back_inserter(answer));
        return {{std::move(answer)}};
    }
    const auto& second = kept(*other, "compare");
    if (second.signal->audio.frame_count() != signal.audio.frame_count())
        throw Error(ErrorCode::invalid, "Compared renders must have the same length. Render the same range",
                    {0, "analyze", "compare", {}, {}});
    const Events second_timing(events, *second.project, second.signal->audio.sample_rate, second.signal->start_frame);
    const auto [second_segments, second_result] = listen_to(second);
    std::ranges::move(measured([&](std::ostream& out) {
        write_listening_comparison(out, result, segments, second_result, second_segments, timing.get(), second_timing.get());
    }), std::back_inserter(answer));
    return {{std::move(answer)}};
}

List Listener::analyze_tracks(const HeardProject& heard, const Record& given, const std::stop_token& stop) {
    const Fields fields("analyze_tracks", given, {"start", "end", "section", "tracks", "analyzers", "bars", "mix_only"});
    ListeningTableRequest request{.analyzers = fields.analyzers("loudness,bands"), .tracks = fields.tracks("tracks"), .mix_only = fields.flag("mix_only")};
    if (request.mix_only && !request.tracks.empty()) fields.refuse("tracks", "omitted with mix_only", "Choose tracks or the mix alone");
    if (const auto bars = fields.whole("bars")) {
        if (*bars < 1 || *bars > 100'000) fields.refuse("bars", "1 to 100000 bars in each section", "Invalid value");
        request.bars = static_cast<unsigned>(*bars);
    }
    admit(Listening::render);
    admit(Listening::measure);
    const auto project = heard();
    const RenderConfig config{.range = fields.range(*project), .production_stereo = true, .domain = hooks_.domain};
    count();
    const auto table = until_stopped(stop, [&] { return listen_to_tracks(*project, config, devices_, request, stop); });

    // By name, because a list with an absent value has no length in Lua.
    const auto values = [&](const std::vector<std::optional<double>>& cells) {
        Record result;
        for (std::size_t i = 0; i < cells.size(); ++i)
            if (cells[i]) result.emplace_back(table.columns[i].name, Value{std::round(*cells[i] * 1e4) / 1e4});
        return Value{std::move(result)};
    };
    List rows;
    for (const auto& row : table.rows) {
        List sections;
        for (std::size_t i = 0; i < row.sections.size(); ++i) {
            const auto& [name, segment] = table.sections[i];
            sections.push_back({Record{{"name", {name}}, {"startTick", {segment.start_tick}}, {"endTick", {segment.end_tick}},
                                       {"startBar", {segment.bar}}, {"values", values(row.sections[i])}}});
        }
        rows.push_back({Record{{"kind", {std::string(row.kind)}}, {"id", {row.id}}, {"name", {row.name}}, {"whole", values(row.whole)},
                               {"sections", {std::move(sections)}}}});
    }
    auto answer = place(table.ticks, table.start_frame, table.frames, table.sample_rate);
    answer.emplace_back("rows", Value{std::move(rows)});
    return {{std::move(answer)}};
}

} // namespace kj::script
