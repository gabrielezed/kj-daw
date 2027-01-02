#include <kj/phase.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <numeric>
#include <sstream>

namespace kj {
namespace {

std::string real(double value, double scale = 1000.0) {
    if (!std::isfinite(value)) return "null";
    auto rounded = std::round(value * scale) / scale;
    if (rounded == 0) rounded = 0;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(12) << rounded;
    return out.str();
}

std::string flag(bool value) { return value ? "true" : "false"; }

void write_omissions(std::ostream& out, const std::vector<PhaseOmission>& list) {
    out << '[';
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (i) out << ',';
        out << "{\"reason\":\"" << name_of(list[i].reason) << "\",\"startTick\":" << list[i].start.value
            << ",\"endTick\":" << list[i].end.value << '}';
    }
    out << ']';
}

void write_band(std::ostream& out, const PhaseBand& band) {
    out << "{\"lowHz\":" << real(band.low, 100) << ",\"highHz\":" << real(band.high, 100)
        << ",\"assessable\":" << flag(band.assessable) << ",\"nowDb\":" << real(band.now_db)
        << ",\"nowMinDb\":" << real(band.now_min_db) << ",\"correctedDb\":" << real(band.corrected_db)
        << ",\"correctedMinDb\":" << real(band.corrected_min_db) << ",\"coherence\":" << real(band.coherence, 10000) << '}';
}

void write_band_level(std::ostream& out, const PhaseBandLevel& band) {
    out << "{\"lowHz\":" << real(band.low, 100) << ",\"highHz\":" << real(band.high, 100)
        << ",\"assessable\":" << flag(band.assessable) << ",\"nowDb\":" << real(band.now_db)
        << ",\"correctedDb\":" << real(band.corrected_db) << ",\"coherence\":" << real(band.coherence, 10000) << '}';
}

void write_curve(std::ostream& out, const PhaseCurve& curve) {
    out << "{\"windows\":" << curve.windows << ",\"windowSeconds\":" << real(curve.window_seconds, 100000)
        << ",\"resolutionHz\":" << real(curve.resolution_hz, 1000)
        << ",\"coherenceAvailable\":" << flag(curve.coherence_available) << ",\"bands\":[";
    for (std::size_t i = 0; i < curve.bands.size(); ++i) {
        if (i) out << ',';
        write_band(out, curve.bands[i]);
    }
    out << "]}";
}

void write_measurement(std::ostream& out, const PhaseMeasurement& measurement) {
    out << "{\"fromAsset\":\"" << measurement.from.value << "\",\"toAsset\":\"" << measurement.to.value
        << "\",\"rate\":" << measurement.rate << ",\"shiftFrames\":" << measurement.shift
        << ",\"covered\":[";
    for (std::size_t i = 0; i < measurement.covered.size(); ++i) {
        if (i) out << ',';
        out << '[' << measurement.covered[i].start.value << ',' << measurement.covered[i].end.value << ']';
    }
    out << "],\"spans\":[";
    for (std::size_t i = 0; i < measurement.spans.size(); ++i) {
        if (i) out << ',';
        out << '[' << measurement.spans[i].start << ',' << measurement.spans[i].end << ']';
    }
    out << "],\"coveredFrames\":" << measurement.covered_frames
        << ",\"heardDelayFrames\":" << real(measurement.heard_delay_frames, 1000)
        << ",\"heardDelayMs\":" << real(static_cast<double>(measurement.heard_delay_us) / 1000.0, 10000)
        << ",\"heardDelayUs\":" << measurement.heard_delay_us
        << ",\"recordedDelayFrames\":" << real(measurement.recorded_delay_frames, 1000)
        << ",\"recordedDelayMs\":" << real(static_cast<double>(measurement.recorded_delay_us) / 1000.0, 10000)
        << ",\"recordedDelayUs\":" << measurement.recorded_delay_us
        << ",\"inverted\":" << flag(measurement.inverted) << ",\"heardInverted\":" << flag(measurement.heard_inverted)
        << ",\"strength\":" << real(measurement.strength, 10000) << ",\"clarity\":" << real(measurement.clarity, 10000)
        << ",\"clear\":" << flag(measurement.clear) << ",\"windows\":" << measurement.windows
        << ",\"stereoCancels\":" << flag(measurement.stereo_cancels)
        << ",\"sumDb\":";
    if (measurement.has_level) out << real(measurement.sum_level_db);
    else out << "null";
    out << ",\"bands\":[";
    for (std::size_t i = 0; i < measurement.bands.size(); ++i) {
        if (i) out << ',';
        write_band_level(out, measurement.bands[i]);
    }
    out << "],\"curveRequested\":" << flag(measurement.curve_requested);
    if (measurement.curve_requested) {
        out << ",\"curve\":";
        write_curve(out, measurement.curve);
    }
    out << '}';
}

} // namespace

void write_phase_result(std::ostream& target, const PhaseResult& result) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "{\"algorithm\":{\"name\":\"track-phase\",\"version\":" << result.algorithm_version
        << "},\"revision\":\"" << result.revision << "\",\"range\":{\"startTick\":" << result.range.start.value
        << ",\"endTick\":" << result.range.end.value << ",\"analysedStartTick\":" << result.analysed_range.start.value
        << ",\"analysedEndTick\":" << result.analysed_range.end.value << "},\"units\":{\"delay\":\"frames and microseconds; positive means the second track is later\","
        << "\"level\":\"dB relative to the power sum of the two recordings\",\"frequency\":\"Hz\",\"coherence\":\"0 to 1\"},"
        << "\"levels\":\"" << result.levels << "\",\"channels\":\"" << result.channels
        << "\",\"levelsNote\":\"Recordings as stored, before item and take gain, faders, pan and effects; track polarity switches are included as heard.\","
        << "\"channelsNote\":\"Stereo recordings are summed to mono; a recording whose sides cancel is marked stereo_cancel and not judged.\","
        << "\"maxSeconds\":" << result.max_seconds << ",\"limited\":" << flag(result.limited) << ",\"omitted\":";
    write_omissions(out, result.omitted);
    out << ",\"order\":{\"key\":\"worstDb\",\"direction\":\"ascending: lowest sum level first\","
           "\"basis\":\"energy-weighted mean sum level of A+B relative to the power sum over assessable third-octave bands, at recorded levels, over clear measurements; lower means more cancellation\","
           "\"unassessable\":\"last\"},\"tracks\":[";
    for (std::size_t i = 0; i < result.tracks.size(); ++i) {
        if (i) out << ',';
        const auto& track = result.tracks[i];
        out << "{\"id\":\"" << track.id.value << "\",\"name\":" << json_quote(track.name)
            << ",\"inverted\":" << flag(track.inverted) << ",\"stereo\":" << flag(track.stereo)
            << ",\"stereoCancels\":" << flag(track.stereo_cancels) << ",\"omitted\":";
        write_omissions(out, track.omitted);
        out << '}';
    }
    out << "],\"pairs\":[";
    std::vector<std::size_t> order(result.pairs.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::vector<std::optional<double>> worst(result.pairs.size());
    std::vector<bool> needs(result.pairs.size(), false);
    for (std::size_t i = 0; i < result.pairs.size(); ++i) {
        worst[i] = phase_pair_worst_level_db(result.pairs[i]);
        needs[i] = phase_pair_needs_correction(result.pairs[i]);
    }
    std::ranges::sort(order, [&](std::size_t a, std::size_t b) {
        const auto& first = result.pairs[a];
        const auto& second = result.pairs[b];
        if (worst[a].has_value() != worst[b].has_value()) return worst[a].has_value();
        if (worst[a] && *worst[a] != *worst[b]) return *worst[a] < *worst[b];
        if (first.from != second.from) return first.from.value < second.from.value;
        return first.to.value < second.to.value;
    });
    for (std::size_t index = 0; index < order.size(); ++index) {
        if (index) out << ',';
        const auto position = order[index];
        const auto& pair = result.pairs[position];
        out << "{\"from\":\"" << pair.from.value << "\",\"to\":\"" << pair.to.value << "\",\"worstDb\":";
        if (worst[position]) out << real(*worst[position]);
        else out << "null";
        out << ",\"status\":\""
            << (!worst[position] ? (needs[position] ? "needs-correction" : "not-assessable")
                                 : needs[position] ? "needs-correction" : "clear")
            << "\",\"omitted\":";
        write_omissions(out, pair.omitted);
        out << ",\"measurements\":[";
        for (std::size_t i = 0; i < pair.measurements.size(); ++i) {
            if (i) out << ',';
            write_measurement(out, pair.measurements[i]);
        }
        out << "]}";
    }
    out << "]}";
    target << out.str();
}

} // namespace kj
