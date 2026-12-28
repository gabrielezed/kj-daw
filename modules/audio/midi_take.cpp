#include <kj/midi_take.hpp>

#include <map>

namespace kj {

MidiPerformance finish_midi(const MidiCapture& capture, const TempoIndex& timing, Tick origin, Tick loop) {
    MidiPerformance result;
    result.limited = capture.full.load();
    const auto start = timing.frame(origin).value;
    const auto period = timing.frame(loop).value;
    const auto tick = [&](std::uint64_t frame) {
        if (!period) return timing.tick({start + frame}).value - origin.value;
        return static_cast<std::int64_t>(frame / period) * loop.value +
               std::min(loop.value - 1, timing.tick({frame % period}).value);
    };
    const auto end = std::max<std::int64_t>(1, tick(capture.end.load()));
    result.length = {period ? loop.value : end};
    std::map<std::uint64_t, MidiCapture::Entry> held;
    std::map<unsigned, std::map<std::int64_t, int>> lanes;
    const auto close = [&](const MidiCapture::Entry& key, std::int64_t until) {
        auto first = std::min(end - 1, tick(key.frame));
        until = std::clamp(until, first + 1, end);
        while (first < until) {
            if (result.notes.size() == max_entities) { result.limited = true; break; }
            const auto local = first % result.length.value;
            const auto length = std::min(until - first, result.length.value - local);
            result.notes.push_back({{local}, {length}, key.pitch, key.value});
            first += length;
        }
    };
    auto events = std::vector<MidiCapture::Entry>(capture.events().begin(), capture.events().end());
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.frame < b.frame; });
    for (const auto& event : events) {
        const auto time = std::min(end - 1, tick(event.frame));
        if (event.kind == ProcessorEventKind::note) {
            if (event.on) held[event.token] = event;
            else if (auto key = held.extract(event.token)) close(key.mapped(), tick(event.frame));
            continue;
        }
        const auto bend = event.kind == ProcessorEventKind::pitch_bend;
        const auto number = bend ? control_pitch_bend : event.kind == ProcessorEventKind::pressure ? control_pressure : event.pitch;
        if (number <= max_controller || bend || number == control_pressure)
            lanes[number][time % result.length.value] = static_cast<int>(event.value) - (bend ? pitch_bend_limit : 0);
    }
    for (const auto& key : held) close(key.second, end);
    std::ranges::stable_sort(result.notes, {}, &NoteData::start);
    for (const auto& [number, samples] : lanes) {
        auto& points = result.controls.emplace_back(ControlLane{number, {}}).points;
        // Exact collinear reduction. Switches hold until the tick before
        // their next transition, continuous controls interpolate linearly.
        for (const auto& [time, value] : samples) {
            if (number >= 64 && number <= 69 && !points.empty() && points.back().at.value + 1 < time)
                points.push_back({{time - 1}, points.back().value});
            if (points.size() >= 2) {
                const auto& a = points[points.size() - 2];
                const auto& b = points.back();
                if ((b.value - a.value) * (time - b.at.value) == (value - b.value) * (b.at.value - a.at.value))
                    points.pop_back();
            }
            points.push_back({{time}, value});
        }
    }
    return result;
}

} // namespace kj
