#include "sample_music.hpp"

#include <algorithm>
#include <numeric>

namespace kj {

using namespace sample;

namespace {

// --- Attacks -----------------------------------------------------------------------------------------------------

constexpr std::size_t flux_window = 1024;

// Rise of the compressed spectrum between neighboring frames, so that a change of note counts even when the level
// does not move.
std::vector<double> attacks(const Signal& signal, const std::vector<double>& level, std::stop_token stop) {
    const auto window = hann(flux_window);
    const auto floor = silence_level(level);
    std::vector<std::complex<double>> spectrum(flux_window);
    std::vector<double> before(flux_window / 2), result(level.size());
    for (std::size_t f = 0; f < level.size(); ++f) {
        if (f % 64 == 0) check_audio_stop(stop);
        if (level[f] < floor) {
            std::ranges::fill(before, 0.0);
            continue;
        }
        const auto first = signal.center(f) - static_cast<std::ptrdiff_t>(flux_window / 2);
        for (std::size_t i = 0; i < flux_window; ++i)
            spectrum[i] = window[i] * signal.at(first + static_cast<std::ptrdiff_t>(i));
        signal_fft(spectrum);
        double rise = 0;
        for (std::size_t bin = 1; bin < before.size(); ++bin) {
            const auto now = std::log1p(10 * std::abs(spectrum[bin]));
            rise += std::max(0.0, now - before[bin]);
            before[bin] = now;
        }
        result[f] = rise;
    }
    return result;
}

double median(std::vector<double> values) {
    if (values.empty()) return 0;
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::ranges::nth_element(values, middle);
    return *middle;
}

// Attack frames that stand out from the half second around them, at least 60 ms apart.
std::vector<std::size_t> attack_peaks(const std::vector<double>& rise) {
    const auto highest = rise.empty() ? 0.0 : *std::ranges::max_element(rise);
    std::vector<std::size_t> result;
    for (std::size_t f = 0; f < rise.size(); ++f) {
        const auto near = [&](std::size_t reach) {
            const auto first = f > reach ? f - reach : 0;
            return std::span(rise).subspan(first, std::min(rise.size(), f + reach + 1) - first);
        };
        if (rise[f] < 0.1 * highest || rise[f] < std::ranges::max(near(3))) continue;
        const auto around = near(25);
        if (rise[f] < 1.5 * median({around.begin(), around.end()}) + 0.05 * highest) continue;
        if (!result.empty() && f - result.back() < 6) continue;
        result.push_back(f);
    }
    return result;
}

// --- Phrases -----------------------------------------------------------------------------------------------------

// A pause lies this far under the loud parts of the range, or just over its background noise when that is louder.
constexpr double pause_below = -30, pause_over_noise = 6, pause_nearest = -15; // dB
constexpr std::size_t shortest_sound = 5;

struct Stretch {
    std::size_t first, last;
};

std::vector<Stretch> sounding(const std::vector<double>& level, double shortest_pause) {
    auto sorted = level;
    std::ranges::sort(sorted);
    const auto loud = std::min(sorted[sorted.size() * 9 / 10], sorted.back() - 3), background = sorted[sorted.size() / 10];
    const auto threshold = std::max(silence_level(level), std::clamp(background + pause_over_noise, loud + pause_below, loud + pause_nearest));
    const auto pause = static_cast<std::size_t>(std::lround(shortest_pause / hop_seconds));
    std::vector<Stretch> raw, result;
    for (std::size_t f = 0; f < level.size(); ++f) {
        if (level[f] < threshold) continue;
        if (!raw.empty() && raw.back().last == f) ++raw.back().last;
        else raw.push_back({f, f + 1});
    }
    // Clicks do not make a phrase, and short gaps such as a closed consonant do not end one.
    std::erase_if(raw, [&](const Stretch& s) { return s.last - s.first < shortest_sound; });
    for (const auto& stretch : raw) {
        if (!result.empty() && stretch.first - result.back().last < pause) result.back().last = stretch.last;
        else result.push_back(stretch);
    }
    return result;
}

// Where the sound near a frame begins, moved back to a zero crossing: a cut there neither clicks nor loses the attack.
double attack_start(const Signal& signal, double seconds) {
    const auto center = static_cast<std::ptrdiff_t>(seconds * signal.rate);
    const auto reach = static_cast<std::ptrdiff_t>(0.02 * signal.rate), width = reach / 20;
    const auto level = [&](std::ptrdiff_t at) {
        double sum = 0;
        for (auto i = at; i < at + width; ++i) sum += std::abs(static_cast<double>(signal.at(i)));
        return sum;
    };
    double highest = 0, lowest = std::numeric_limits<double>::infinity();
    auto quietest = center;
    for (auto at = center - reach; at < center + reach; at += width) {
        const auto here = level(at);
        highest = std::max(highest, here);
        if (here <= lowest) lowest = here, quietest = at; // After the end of the sound before.
    }
    auto start = center;
    if (lowest < 0.2 * highest) // Otherwise the sound goes on through the change of note.
        for (start = quietest; start < center + reach && level(start) < lowest + 0.2 * (highest - lowest);) start += width;
    const auto earliest = start - reach / 4;
    for (auto at = start; at >= earliest; --at)
        if (signal.at(at) == 0 || (signal.at(at - 1) < 0) != (signal.at(at) < 0)) return static_cast<double>(at) / signal.rate;
    return static_cast<double>(start) / signal.rate;
}

} // namespace

SampleCuts sample::phrases(const Signal& signal, const std::vector<double>& level, double shortest_pause) {
    SampleCuts result;
    const auto stretches = sounding(level, shortest_pause);
    for (std::size_t i = 0; i < stretches.size(); ++i) {
        const auto start = signal.source_frame(attack_start(signal, static_cast<double>(stretches[i].first) * hop_seconds));
        result.phrases.push_back({start, signal.edge(stretches[i].last)});
        if (i == 0) continue;
        const auto pause = static_cast<double>(stretches[i].first - stretches[i - 1].last) * hop_seconds;
        result.cuts.push_back({start, SampleCutKind::phrase, 50 + 50 * std::min(1.0, pause)});
    }
    result.total = result.cuts.size();
    return result;
}

SampleCuts detect_sample_phrases(const SampleView& view, double shortest_pause, std::stop_token stop) {
    const auto signal = prepare(view, stop);
    return phrases(signal, levels(signal, stop), shortest_pause);
}

SampleCuts sample::cuts(const Signal& signal, const std::vector<double>& level, const SampleNotes& notes,
                        const std::vector<double>& rise) {
    auto result = phrases(signal, level, sample_default_pause);
    const auto highest = *std::ranges::max_element(rise);
    const auto strength = [&](std::size_t frame) {
        double value = 0;
        for (auto f = frame > 3 ? frame - 3 : 0; f < std::min(rise.size(), frame + 6); ++f) value = std::max(value, rise[f]);
        return highest > 0 ? 49 * value / highest : 0;
    };
    const auto add = [&](std::size_t frame) {
        const auto at = signal.source_frame(attack_start(signal, static_cast<double>(frame) * hop_seconds));
        const auto gap = signal.source_rate / 20;
        const auto phrase = std::ranges::find_if(result.phrases, [&](const auto& p) { return at >= p.start && at < p.end; });
        if (phrase == result.phrases.end() || at < phrase->start + gap || at + gap > phrase->end) return;
        result.cuts.push_back({at, SampleCutKind::note, strength(frame)});
    };
    if (notes.texture == SampleTexture::single) {
        for (const auto& segment : notes.segments)
            if (segment.kind == SampleSegmentKind::note)
                add(static_cast<std::size_t>(static_cast<double>(segment.frames.start - signal.start) / signal.source_rate / hop_seconds + 0.5));
    } else {
        for (const auto frame : attack_peaks(rise)) add(frame);
    }
    std::ranges::stable_sort(result.cuts, {}, &SampleCut::frame);
    const auto repeated = std::ranges::unique(result.cuts, {}, &SampleCut::frame);
    result.cuts.erase(repeated.begin(), repeated.end());
    result.total = result.cuts.size();
    if (result.cuts.size() > sample_analysis_max_cuts) result.cuts.resize(sample_analysis_max_cuts);
    return result;
}

std::vector<double> sample::attack_curve(const Signal& signal, const std::vector<double>& level, std::stop_token stop) {
    return attacks(signal, level, stop);
}

} // namespace kj
