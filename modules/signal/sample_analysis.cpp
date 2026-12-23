#include "sample_music.hpp"

#include <ostream>
#include <span>

namespace kj {

SampleAnalysis analyze_sample(const SampleView& view, std::stop_token stop) { return analyze_sample(view, {}, stop); }

SampleAnalysis analyze_sample(const SampleView& view, const SampleContext& context, std::stop_token stop) {
    const auto signal = sample::prepare(view, stop);
    const auto levels = sample::levels(signal, stop);
    const auto attacks = sample::attack_curve(signal, levels, stop);
    SampleAnalysis result{view.range, view.rate, sample::notes(signal, levels, stop), {}, {}, {}, {}, {}, {}};
    result.keys = sample::keys(signal, result.notes, stop);
    result.cuts = sample::cuts(signal, levels, result.notes, attacks);
    sample::tempo(result, signal, levels, context, stop);
    result.scales = fit_sample_scales(result.keys.pitch_classes);
    return result;
}

void write_sample_analysis(std::ostream& out, const SampleAnalysis& result, std::optional<SamplePage> page) {
    constexpr std::array textures{"single", "unclear", "silent"};
    constexpr std::array segment_kinds{"note", "unpitched", "silent"};
    constexpr std::array cut_kinds{"phrase", "note"};
    const auto rounded = [](double value, double scale) { return std::round(value * scale) / scale; };
    const auto flag = [](bool value) { return value ? "true" : "false"; };
    const auto range = [&](const FrameRange& frames) {
        out << "\"startFrame\":" << frames.start << ",\"endFrame\":" << frames.end;
    };
    // Positions only make sense once somebody has confirmed where the beat is.
    const auto position = [&](std::uint64_t frame) {
        if (!result.grid) return;
        const auto [bar, beat] = sample_position(*result.grid, frame, result.rate);
        out << ",\"bar\":" << bar << ",\"beat\":" << rounded(beat, 100);
    };
    const auto length = [&](const FrameRange& frames) {
        if (result.grid)
            out << ",\"beats\":" << rounded(static_cast<double>(frames.end - frames.start) / result.rate * result.grid->bpm / 60, 100);
    };
    const auto name = [](int note) {
        const auto key = sample_key_name((note % 12 + 12) % 12, SampleScale::major);
        return key.substr(0, key.find(' '));
    };
    const auto names = [&](unsigned classes) {
        const char* comma = "";
        out << '[';
        for (int i = 0; i < 12; ++i)
            if (classes >> i & 1) out << std::exchange(comma, ",") << '"' << name(i) << '"';
        out << ']';
    };
    out << "{\"algorithm\":\"sample-analysis\",\"version\":" << sample_analysis_version << ',';
    range(result.frames);
    const auto& notes = result.notes;
    out << ",\"sampleRateHz\":" << result.rate << ",\"notes\":{\"texture\":\"" << textures[static_cast<std::size_t>(notes.texture)]
        << "\",\"pitchedPercent\":" << rounded(notes.pitched, 10) << ",\"tuningCents\":" << rounded(notes.tuning, 10)
        << ",\"total\":" << notes.total << ",\"truncated\":" << flag(notes.total > notes.segments.size()) << ",\"segments\":[";
    const char* separator = "";
    for (const auto& segment : page ? std::span<const SampleSegment>{} : std::span(notes.segments)) {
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
    out << "]},\"scales\":[";
    separator = "";
    for (const auto& scale : result.scales) {
        out << std::exchange(separator, ",") << "{\"names\":[";
        const char* comma = "";
        for (const auto& known : sample_scale_names(scale.root, scale.harmonic_minor)) out << std::exchange(comma, ",") << '"' << known << '"';
        out << "],\"insidePercent\":" << rounded(scale.inside, 10) << ",\"notes\":";
        names(sample_scale_notes(scale.root, scale.harmonic_minor));
        out << ",\"outside\":";
        names(scale.outside);
        out << ",\"unused\":";
        names(scale.unused);
        out << '}';
    }
    out << "],";
    if (page) {
        const auto phrases = summarize_phrases(result);
        const auto first = std::min(page->offset, phrases.size()), last = std::min(phrases.size(), first + page->limit);
        out << "\"summary\":{\"total\":" << phrases.size() << ",\"offset\":" << first << ",\"nextOffset\":";
        if (last < phrases.size()) out << last;
        else out << "null";
        out << ",\"items\":[";
        separator = "";
        for (const auto& phrase : std::span(phrases).subspan(first, last - first)) {
            out << std::exchange(separator, ",") << '{';
            range(phrase.frames);
            position(phrase.frames.start);
            length(phrase.frames);
            if (phrase.lowest) out << ",\"lowest\":" << *phrase.lowest << ",\"highest\":" << *phrase.highest;
            out << ",\"bars\":[";
            const char* comma = "";
            for (const auto& bar : phrase.bars) {
                out << std::exchange(comma, ",") << "{\"bar\":";
                if (result.grid) out << bar.bar;
                else out << "null";
                out << ",\"notes\":[";
                const char* inner = "";
                for (const auto& [note, share] : bar.notes)
                    out << std::exchange(inner, ",") << "{\"note\":" << note << ",\"name\":\"" << name(note) << "\",\"percent\":" << rounded(share, 1) << '}';
                out << "]}";
            }
            out << "]}";
        }
        out << "]},";
    }
    out << "\"phrases\":[";
    separator = "";
    for (const auto& phrase : page ? std::span<const FrameRange>{} : std::span(result.cuts.phrases)) {
        out << std::exchange(separator, ",") << '{';
        range(phrase);
        position(phrase.start);
        length(phrase);
        out << '}';
    }
    out << "],\"cuts\":{\"total\":" << result.cuts.total << ",\"truncated\":" << flag(result.cuts.total > result.cuts.cuts.size())
        << ",\"items\":[";
    separator = "";
    for (const auto& cut : page ? std::span<const SampleCut>{} : std::span(result.cuts.cuts)) {
        out << std::exchange(separator, ",") << "{\"frame\":" << cut.frame << ",\"kind\":\"" << cut_kinds[static_cast<std::size_t>(cut.kind)]
            << "\",\"strength\":" << rounded(cut.strength, 10);
        position(cut.frame);
        out << '}';
    }
    constexpr std::array origins{"rhythm", "length", "file", "voice"};
    out << "]},\"tempo\":{\"confirmed\":";
    if (result.grid)
        out << "{\"bpm\":" << rounded(result.grid->bpm, 1000) << ",\"firstBeatFrame\":" << result.grid->first_beat << ",\"beatsPerBar\":"
            << result.grid->beats_per_bar << '}';
    else out << "null";
    out << ",\"variable\":";
    if (result.pulse) {
        out << "{\"slowestBpm\":" << rounded(result.pulse->slowest, 10) << ",\"fastestBpm\":" << rounded(result.pulse->fastest, 10)
            << ",\"beatFrames\":[";
        separator = "";
        for (const auto beat : result.pulse->beats) out << std::exchange(separator, ",") << beat;
        out << "]}";
    } else out << "null";
    out << ",\"candidates\":[";
    separator = "";
    for (const auto& tempo : result.tempos) {
        out << std::exchange(separator, ",") << "{\"bpm\":" << rounded(tempo.bpm, 1000) << ",\"confidence\":" << rounded(tempo.confidence, 10)
            << ",\"firstBeatFrame\":" << tempo.first_beat << ",\"loopBeats\":";
        if (tempo.beats) out << tempo.beats;
        else out << "null";
        out << ",\"firstBarFrame\":" << tempo.first_bar << ",\"beatsPerBar\":" << tempo.beats_per_bar << ",\"origin\":\""
            << origins[static_cast<std::size_t>(tempo.origin)] << "\"}";
    }
    out << "]}}";
}

} // namespace kj
