#include "sample_music.hpp"

#include <algorithm>
#include <bit>
#include <map>
#include <numeric>

namespace kj {

namespace {

constexpr std::array major_steps{0, 2, 4, 5, 7, 9, 11}, harmonic_minor_steps{0, 2, 3, 5, 7, 8, 11};
constexpr double heard_share = 0.03;              // Of the sounding time. Less is a passing note or a stray partial.
constexpr double below_best = 4, least_inside = 75; // Percent

std::string pitch_name(int pitch_class) {
    const auto key = sample_key_name((pitch_class % 12 + 12) % 12, SampleScale::major);
    return key.substr(0, key.find(' '));
}

} // namespace

unsigned sample_scale_notes(int root, bool harmonic_minor) {
    unsigned notes = 0;
    for (const auto step : harmonic_minor ? harmonic_minor_steps : major_steps) notes |= 1u << ((root + step) % 12);
    return notes;
}

std::vector<std::string> sample_scale_names(int root, bool harmonic_minor) {
    if (harmonic_minor) return {pitch_name(root) + " harmonic minor"};
    return {pitch_name(root) + " major", pitch_name(root + 9) + " minor", pitch_name(root + 2) + " dorian",
            pitch_name(root + 7) + " mixolydian", pitch_name(root + 5) + " lydian", pitch_name(root + 4) + " phrygian",
            pitch_name(root + 11) + " locrian"};
}

std::vector<SampleScaleFit> fit_sample_scales(const std::array<double, 12>& sounding) {
    const auto total = std::accumulate(sounding.begin(), sounding.end(), 0.0);
    std::vector<SampleScaleFit> result;
    if (!(total > 0)) return result;
    unsigned heard = 0;
    for (std::size_t i = 0; i < sounding.size(); ++i) heard |= (sounding[i] >= heard_share * total ? 1u : 0u) << i;
    for (const bool harmonic : {false, true})
        for (int root = 0; root < 12; ++root) {
            const auto notes = sample_scale_notes(root, harmonic);
            double inside = 0;
            for (std::size_t i = 0; i < sounding.size(); ++i)
                if (notes >> i & 1) inside += sounding[i];
            result.push_back({root, harmonic, 100 * inside / total, heard & ~notes, notes & ~heard});
        }
    // Between equal scales the one that leaves fewer notes unheard says more. Major comes before harmonic minor.
    std::ranges::stable_sort(result, [](const auto& a, const auto& b) {
        if (std::abs(a.inside - b.inside) > 0.05) return a.inside > b.inside;
        return std::popcount(a.unused) < std::popcount(b.unused);
    });
    const auto least = std::max(least_inside, result.front().inside - below_best);
    std::erase_if(result, [&](const auto& scale) { return scale.inside < least; });
    return result;
}

std::vector<SamplePhrase> summarize_phrases(const SampleAnalysis& heard) {
    constexpr std::size_t most_notes = 4;
    std::vector<SamplePhrase> result;
    for (const auto& frames : heard.cuts.phrases) {
        SamplePhrase phrase{frames};
        std::map<std::int64_t, std::map<int, double>> bars;
        for (const auto& segment : heard.notes.segments) {
            if (segment.kind != SampleSegmentKind::note) continue;
            auto from = std::max(segment.frames.start, frames.start);
            const auto to = std::min(segment.frames.end, frames.end);
            if (from >= to) continue;
            phrase.lowest = std::min(phrase.lowest.value_or(segment.note), segment.note);
            phrase.highest = std::max(phrase.highest.value_or(segment.note), segment.note);
            if (!heard.grid) {
                bars[0][segment.note] += static_cast<double>(to - from);
                continue;
            }
            // A note held over a bar line counts in both bars.
            const auto bar_frames = heard.grid->beats_per_bar * 60.0 * heard.rate / heard.grid->bpm;
            while (from < to) {
                const auto bar = sample_position(*heard.grid, from, heard.rate).bar;
                const auto line = static_cast<double>(heard.grid->first_beat) + static_cast<double>(bar) * bar_frames;
                const auto end = std::clamp(static_cast<std::uint64_t>(std::max(0.0, std::ceil(line))), from + 1, to);
                bars[bar][segment.note] += static_cast<double>(end - from);
                from = end;
            }
        }
        for (const auto& [bar, lengths] : bars) {
            SampleBarNotes entry{bar, {lengths.begin(), lengths.end()}};
            const auto total = std::accumulate(entry.notes.begin(), entry.notes.end(), 0.0, [](double sum, const auto& n) { return sum + n.second; });
            for (auto& [note, share] : entry.notes) share *= 100 / total;
            std::ranges::stable_sort(entry.notes, std::ranges::greater{}, &std::pair<int, double>::second);
            // A note that only touches the bar line belongs to the next bar.
            std::erase_if(entry.notes, [](const auto& note) { return note.second < 3; });
            if (entry.notes.size() > most_notes) entry.notes.resize(most_notes);
            phrase.bars.push_back(std::move(entry));
        }
        result.push_back(std::move(phrase));
    }
    return result;
}

} // namespace kj
