#include <kj/listening.hpp>
#include <kj/playback.hpp>

#include "production_render.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <iomanip>
#include <ostream>
#include <thread>

namespace kj {
namespace {

std::vector<ListeningTable::Section> table_sections(const Project& project, unsigned bars, const ProductionRender& render,
                                                    std::uint64_t frames, unsigned rate) {
    const TempoIndex tempo(project.tempos, rate);
    const MeterIndex meter(project.meters);
    std::vector<ListeningTable::Section> result;
    const auto add = [&](std::string name, Tick start, Tick end) {
        start = std::max(start, render.ticks.start);
        end = std::min(end, render.ticks.end);
        if (start >= end) return;
        const auto frame_of = [&](Tick tick) { return std::min(frames, tempo.frame(tick).value - render.start); };
        const FrameRange range{frame_of(start), frame_of(end)};
        if (range.start >= range.end) return;
        if (result.size() == listening_table_max_sections)
            throw Error(ErrorCode::limit, "Too many sections to measure. Choose longer sections or a shorter range");
        result.push_back({std::move(name), {range, start.value, end.value, meter.position(start).bar}});
    };
    if (!bars) {
        for (const auto& marker : project.markers)
            if (marker.length.value) add(marker.name, marker.start, {marker.start.value + marker.length.value});
        if (!result.empty()) return result;
        bars = listening_table_default_bars;
    }
    for (auto start = render.ticks.start; start < render.ticks.end;) {
        auto end = start;
        for (unsigned i = 0; i < bars && end < render.ticks.end; ++i) {
            const auto next = meter.next_bar(end);
            if (next <= end) break;
            end = next;
        }
        if (end <= start) break;
        add({}, start, end);
        start = end;
    }
    return result;
}

// Level and peak of one signal over the whole range and each section, from samples that are not clamped.
struct LevelMeter {
    struct Sum { double power{}, peak{}; std::uint64_t frames{}; };
    Sum whole;
    std::vector<Sum> sections;
    void add(std::size_t section, std::span<const float> left, std::span<const float> right) {
        accumulate(sections[section], left, right);
    }
    void add(std::span<const float> left, std::span<const float> right) { accumulate(whole, left, right); }
    static void accumulate(Sum& sum, std::span<const float> left, std::span<const float> right) {
        for (std::size_t i = 0; i < left.size(); ++i) {
            const double l = left[i], r = right[i];
            sum.power += (l * l + r * r) / 2;
            sum.peak = std::max({sum.peak, std::abs(l), std::abs(r)});
        }
        sum.frames += left.size();
    }
    static std::optional<double> level(const Sum& sum) {
        if (!sum.frames || sum.power <= 0) return std::nullopt;
        return 10 * std::log10(sum.power / static_cast<double>(sum.frames));
    }
    static std::optional<double> peak(const Sum& sum) {
        return sum.peak > 0 ? std::optional{20 * std::log10(sum.peak)} : std::nullopt;
    }
};

} // namespace

ListeningTable listen_to_tracks(const Project& project, RenderConfig config, const DeviceCatalog& devices,
                                const ListeningTableRequest& request, std::stop_token stop) {
    config.production_stereo = true;
    for (const auto id : request.tracks)
        if (std::ranges::find(project.tracks, id, &Track::id) == project.tracks.end())
            throw Error(ErrorCode::missing, "Unknown track");
    if (request.mix_only && !request.tracks.empty()) throw Error(ErrorCode::invalid, "Measure the mix alone or chosen tracks, not both");
    const auto render = prepare_production_render(project, config, devices, false, stop);
    const auto channels = render.plan.tracks.size();
    const auto frames = render.end - render.start;

    ListeningTable table{config.sample_rate, render.ticks, render.start, frames, request.analyzers,
                         table_sections(project, request.bars, render, frames, config.sample_rate), {}, {}};
    std::vector<ListeningSegment> segments;
    for (const auto& section : table.sections) segments.push_back(section.segment);

    struct Signal {
        std::size_t node;      // As MixScratch::outputs numbers them; the mix has none.
        std::uint64_t latency; // How far the signal trails the arrangement where it is measured.
        ListeningStream stream;
        LevelMeter meter;
        std::vector<std::int16_t> pcm{}; // Interleaved samples the analyzers have not heard yet.
        bool sounding{true};
    };
    std::vector<Signal> signals;
    const auto add = [&](std::string_view kind, std::uint64_t id, std::string name, std::size_t node, std::uint64_t latency,
                         bool sounding = true) {
        if (table.rows.size() > listening_table_max_rows)
            throw Error(ErrorCode::limit, "Too many tracks to measure. Choose up to " + std::to_string(listening_table_max_rows));
        table.rows.push_back({kind, id, std::move(name), {}, {}});
        signals.push_back({node, latency, ListeningStream(request.analyzers, config.sample_rate, 2),
                           LevelMeter{{}, std::vector<LevelMeter::Sum>(segments.size())}, {}, sounding});
    };
    add("mix", 0, "Mix", ~std::size_t{}, render.mix.latency);
    for (const auto& track : project.tracks) {
        const auto channel = static_cast<std::size_t>(std::ranges::find(render.plan.tracks, track.id) - render.plan.tracks.begin());
        const bool chosen = std::ranges::find(request.tracks, track.id) != request.tracks.end();
        if (request.mix_only || (request.tracks.empty() ? channel == channels : !chosen)) continue;
        add("track", track.id.value, track.name, channel, channel < channels ? render.mix.routes[channel].chain_latency : 0,
            channel < channels);
    }
    if (request.tracks.empty() && !request.mix_only)
        for (std::size_t i = 0; i < render.mix.groups.size(); ++i) {
            const auto& group = render.mix.groups[i];
            add("group", group.id.value, project.groups[i].name, channels + i, group.input_latency + group.chain_latency);
        }
    if (table.rows.size() * std::max<std::size_t>(1, segments.size()) > listening_table_max_cells)
        throw Error(ErrorCode::limit, "The table is too large. Choose fewer tracks or longer sections");

    // The render feeds every signal and collects PCM. About once a second the analyzers catch up, several signals at a
    // time: they cost far more than the render. Half the processor stays free for playback.
    const std::size_t batch = std::size_t{config.sample_rate} * 2;
    const std::size_t workers = std::min<std::size_t>(signals.size(), std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u));
    const auto analyze = [&] {
        std::atomic<std::size_t> next{};
        const auto work = [&] {
            for (std::size_t i = next++; i < signals.size(); i = next++) {
                signals[i].stream.feed(signals[i].pcm);
                signals[i].pcm.clear();
            }
        };
        std::vector<std::future<void>> others;
        for (std::size_t i = 1; i < workers; ++i) others.push_back(std::async(std::launch::async, work));
        work();
        for (auto& other : others) other.get();
    };
    // Measures the part of a signal's block that carries arrangement frames of the range.
    const auto measure = [&](Signal& signal, std::uint64_t first, std::span<const float> left, std::span<const float> right) {
        const auto begin = render.start + signal.latency, end = render.end + signal.latency;
        const auto from = std::max(first, begin), to = std::min(first + left.size(), end);
        if (from >= to) return;
        left = left.subspan(static_cast<std::size_t>(from - first), static_cast<std::size_t>(to - from));
        right = right.subspan(static_cast<std::size_t>(from - first), left.size());
        for (std::size_t i = 0; i < left.size(); ++i) {
            signal.pcm.push_back(quantize_pcm16(left[i]));
            signal.pcm.push_back(quantize_pcm16(right[i]));
        }
        signal.meter.add(left, right);
        const auto at = from - begin;
        for (std::size_t i = 0; i < segments.size(); ++i) {
            const auto a = std::max(at, segments[i].frames.start), b = std::min(at + left.size(), segments[i].frames.end);
            if (a < b) signal.meter.add(i, left.subspan(static_cast<std::size_t>(a - at), static_cast<std::size_t>(b - a)),
                                        right.subspan(static_cast<std::size_t>(a - at), static_cast<std::size_t>(b - a)));
        }
    };
    std::vector<StereoBlock> outputs(channels + render.mix.groups.size());
    const ChannelObserver observer{outputs, [&](std::uint64_t first, std::size_t count) {
        for (auto& signal : signals) {
            if (signal.node >= outputs.size()) continue;
            measure(signal, first, std::span(outputs[signal.node].left).first(count), std::span(outputs[signal.node].right).first(count));
        }
    }};
    std::uint64_t emitted = render.start + render.mix.latency;
    process_production_mix(render, playback_block, stop, [&](std::span<const float> left, std::span<const float> right) {
        measure(signals.front(), emitted, left, right);
        emitted += left.size();
        if (signals.front().pcm.size() >= batch) analyze();
    }, observer);
    analyze();

    table.columns = {{"peak", "dBFS"}, {"level", "dBFS RMS"}, {"contribution", "dB relative to the mix"}};
    for (const auto* analyzer : request.analyzers)
        for (const auto& value : analyzer->measures)
            table.columns.push_back({std::string(analyzer->id) + '.' + std::string(value.name), std::string(value.unit)});
    const auto cells = [&](const LevelMeter::Sum& own, const LevelMeter::Sum& mix, const std::vector<Measure>& measures) {
        std::vector<std::optional<double>> values(table.columns.size());
        const auto level = LevelMeter::level(own), total = LevelMeter::level(mix);
        values[0] = LevelMeter::peak(own);
        values[1] = level;
        if (level && total) values[2] = *level - *total;
        for (const auto& heard : measures) {
            const auto column = std::ranges::find(table.columns, heard.name, &ListeningTable::Column::name);
            if (column == table.columns.end()) continue;
            auto value = heard.value;
            // The analyzers hear 16 bits. A peak above full scale only survives in the meter, as in an export.
            if (value && values[0] && heard.name == "loudness.truePeakDbtp") value = std::max(*value, *values[0]);
            values[static_cast<std::size_t>(column - table.columns.begin())] = value;
        }
        return values;
    };
    for (std::size_t i = 0; i < signals.size(); ++i) {
        check_audio_stop(stop);
        auto& signal = signals[i];
        ListeningResult heard;
        if (signal.sounding) heard = signal.stream.finish(segments);
        else heard.segments.resize(segments.size());
        table.rows[i].whole = cells(signal.meter.whole, signals.front().meter.whole, heard.whole);
        for (std::size_t s = 0; s < segments.size(); ++s)
            table.rows[i].sections.push_back(cells(signal.meter.sections[s], signals.front().meter.sections[s], heard.segments[s]));
    }
    return table;
}

void write_listening_table(std::ostream& out, const ListeningTable& table) {
    const auto text = [&](std::string_view value) {
        out << '"';
        for (const char c : value) {
            if (c == '"' || c == '\\') out << '\\' << c;
            else if (static_cast<unsigned char>(c) < 0x20) out << ' ';
            else out << c;
        }
        out << '"';
    };
    const auto values = [&](const std::vector<std::optional<double>>& cells) {
        out << '[';
        for (std::size_t i = 0; i < cells.size(); ++i) {
            out << (i ? "," : "");
            if (!cells[i] || !std::isfinite(*cells[i])) out << "null";
            else out << std::round(*cells[i] * 100) / 100 + 0.0; // + 0.0 turns -0 into 0.
        }
        out << ']';
    };
    out << "{\"analyzers\":[";
    for (std::size_t i = 0; i < table.analyzers.size(); ++i)
        out << (i ? "," : "") << "{\"id\":" << std::quoted(table.analyzers[i]->id) << ",\"version\":" << table.analyzers[i]->version << '}';
    out << "],\"columns\":[";
    for (std::size_t i = 0; i < table.columns.size(); ++i)
        out << (i ? "," : "") << "{\"name\":" << std::quoted(table.columns[i].name) << ",\"unit\":" << std::quoted(table.columns[i].unit) << '}';
    out << "],\"sections\":[";
    for (std::size_t i = 0; i < table.sections.size(); ++i) {
        const auto& [name, segment] = table.sections[i];
        out << (i ? ",{" : "{");
        if (!name.empty()) {
            out << "\"name\":";
            text(name);
            out << ',';
        }
        out << "\"startBar\":" << segment.bar << ",\"startTick\":" << segment.start_tick << ",\"endTick\":" << segment.end_tick
            << ",\"startFrame\":\"" << segment.frames.start << "\",\"endFrame\":\"" << segment.frames.end << "\"}";
    }
    out << "],\"rows\":[";
    for (std::size_t i = 0; i < table.rows.size(); ++i) {
        const auto& row = table.rows[i];
        out << (i ? "," : "") << "{\"kind\":\"" << row.kind << "\",";
        if (row.id) out << "\"id\":\"" << row.id << "\",";
        out << "\"name\":";
        text(row.name);
        out << ",\"whole\":";
        values(row.whole);
        out << ",\"sections\":[";
        for (std::size_t s = 0; s < row.sections.size(); ++s) {
            out << (s ? "," : "");
            values(row.sections[s]);
        }
        out << "]}";
    }
    out << "]}";
}

} // namespace kj
