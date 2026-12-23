#include "sample_music.hpp"

#include <ostream>

namespace kj {

SampleAnalysis analyze_sample(const SampleView& view, std::stop_token stop) {
    const auto signal = sample::prepare(view, stop);
    const auto levels = sample::levels(signal, stop);
    const auto attacks = sample::attack_curve(signal, levels, stop);
    SampleAnalysis result{view.range, view.rate, sample::notes(signal, levels, stop), {}, {}, {}};
    result.keys = sample::keys(signal, result.notes, stop);
    result.cuts = sample::cuts(signal, levels, result.notes, attacks);
    result.tempos = sample::tempos(signal, attacks, stop);
    return result;
}

void write_sample_analysis(std::ostream& out, const SampleAnalysis& result) {
    constexpr std::array textures{"single", "unclear", "silent"};
    constexpr std::array segment_kinds{"note", "unpitched", "silent"};
    constexpr std::array cut_kinds{"phrase", "note"};
    const auto rounded = [](double value, double scale) { return std::round(value * scale) / scale; };
    const auto flag = [](bool value) { return value ? "true" : "false"; };
    const auto range = [&](const FrameRange& frames) {
        out << "\"startFrame\":" << frames.start << ",\"endFrame\":" << frames.end;
    };
    out << "{\"algorithm\":\"sample-analysis\",\"version\":" << sample_analysis_version << ',';
    range(result.frames);
    const auto& notes = result.notes;
    out << ",\"sampleRateHz\":" << result.rate << ",\"notes\":{\"texture\":\"" << textures[static_cast<std::size_t>(notes.texture)]
        << "\",\"pitchedPercent\":" << rounded(notes.pitched, 10) << ",\"tuningCents\":" << rounded(notes.tuning, 10)
        << ",\"total\":" << notes.total << ",\"truncated\":" << flag(notes.total > notes.segments.size()) << ",\"segments\":[";
    const char* separator = "";
    for (const auto& segment : notes.segments) {
        out << std::exchange(separator, ",") << "{\"kind\":\"" << segment_kinds[static_cast<std::size_t>(segment.kind)] << "\",";
        range(segment.frames);
        if (segment.kind == SampleSegmentKind::note)
            out << ",\"note\":" << segment.note << ",\"cents\":" << rounded(segment.cents, 10)
                << ",\"frequencyHz\":" << rounded(segment.frequency, 100)
                << ",\"confidence\":" << rounded(segment.confidence, 10);
        out << '}';
    }
    out << "]},\"key\":{\"ambiguous\":" << flag(result.keys.ambiguous) << ",\"tuningCents\":" << rounded(result.keys.tuning, 10)
        << ",\"scores\":[";
    separator = "";
    if (!result.keys.candidates.empty())
        for (const auto score : result.keys.scores) out << std::exchange(separator, ",") << rounded(score, 10);
    out << "],\"candidates\":[";
    separator = "";
    const auto write_key = [&](const SampleKey& key) {
        out << "\"name\":\"" << sample_key_name(key.tonic, key.scale) << "\",\"tonic\":" << key.tonic << ",\"scale\":\""
            << (key.scale == SampleScale::major ? "major" : "minor") << "\",\"score\":" << rounded(key.score, 10) << '}';
    };
    for (const auto& key : result.keys.candidates) {
        out << std::exchange(separator, ",") << '{';
        write_key(key);
    }
    out << "],\"sections\":[";
    separator = "";
    for (const auto& section : result.keys.sections) {
        out << std::exchange(separator, ",") << '{';
        range(section.frames);
        out << ",\"ambiguous\":" << flag(section.ambiguous) << ',';
        write_key(section.key);
    }
    out << "]},\"phrases\":[";
    separator = "";
    for (const auto& phrase : result.cuts.phrases) {
        out << std::exchange(separator, ",") << '{';
        range(phrase);
        out << '}';
    }
    out << "],\"cuts\":{\"total\":" << result.cuts.total << ",\"truncated\":" << flag(result.cuts.total > result.cuts.cuts.size())
        << ",\"items\":[";
    separator = "";
    for (const auto& cut : result.cuts.cuts)
        out << std::exchange(separator, ",") << "{\"frame\":" << cut.frame << ",\"kind\":\"" << cut_kinds[static_cast<std::size_t>(cut.kind)]
            << "\",\"strength\":" << rounded(cut.strength, 10) << '}';
    out << "]},\"tempo\":{\"candidates\":[";
    separator = "";
    for (const auto& tempo : result.tempos) {
        out << std::exchange(separator, ",") << "{\"bpm\":" << rounded(tempo.bpm, 1000) << ",\"confidence\":" << rounded(tempo.confidence, 10)
            << ",\"firstBeatFrame\":" << tempo.first_beat << ",\"loopBeats\":";
        if (tempo.beats) out << tempo.beats;
        else out << "null";
        out << '}';
    }
    out << "]}}";
}

} // namespace kj
