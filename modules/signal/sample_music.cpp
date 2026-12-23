#include "sample_music.hpp"

#include <algorithm>
#include <numbers>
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

// --- Tempo -------------------------------------------------------------------------------------------------------

std::vector<SampleTempo> sample::tempos(const Signal& signal, const std::vector<double>& rise, std::stop_token stop) {
    constexpr double slowest = 50, fastest = 220, usual = 120, shortest = 1;
    constexpr double longest_loop = 128, loop_error = 0.1, loop_favor = 1.2; // Beats, beats and factor of the score
    constexpr double regular = 0.2; // Least correlation between the attacks and themselves one beat later
    const auto seconds = static_cast<double>(signal.size()) / signal.rate;
    if (seconds < shortest) return {};
    // Attacks above their local average, so a dense passage does not hide the pulse.
    std::vector<double> pulse(rise.size());
    constexpr std::size_t reach = 20;
    double running = 0;
    for (std::size_t f = 0; f < std::min(reach, rise.size()); ++f) running += rise[f];
    for (std::size_t f = 0; f < rise.size(); ++f) {
        if (f + reach < rise.size()) running += rise[f + reach];
        if (f > reach) running -= rise[f - reach - 1];
        const auto count = std::min(rise.size(), f + reach + 1) - (f > reach ? f - reach : 0);
        pulse[f] = std::max(0.0, rise[f] - running / static_cast<double>(count));
    }
    const auto average = std::accumulate(pulse.begin(), pulse.end(), 0.0) / static_cast<double>(pulse.size());
    double energy = 0;
    for (const auto value : pulse) energy += (value - average) * (value - average);
    if (!(energy > 0)) return {};
    const auto lags = std::min(pulse.size() - 1, static_cast<std::size_t>(4 * 60 / slowest / hop_seconds) + 2);
    std::vector<double> same(lags + 1);
    for (std::size_t lag = 1; lag <= lags; ++lag) {
        check_audio_stop(stop);
        // Neighboring lags count too, because an attack lands between two frames.
        double sum = 0;
        for (std::size_t f = 0; f + lag < pulse.size(); ++f) sum += (pulse[f] - average) * (pulse[f + lag] - average);
        same[lag] = sum / energy * static_cast<double>(pulse.size()) / static_cast<double>(pulse.size() - lag);
    }
    const auto correlation = [&](double lag) {
        const auto at = static_cast<std::size_t>(std::lround(lag));
        if (at < 2 || at + 1 >= same.size()) return 0.0;
        return std::max({same[at - 1], same[at], same[at + 1]});
    };
    struct Found { double bpm, score, regularity; };
    std::vector<Found> found;
    for (double bpm = slowest; bpm <= fastest; bpm *= 1.005) {
        const auto lag = 60 / bpm / hop_seconds;
        double sum = 0, count = 0;
        for (const auto multiple : {1.0, 2.0, 4.0})
            if (multiple * lag + 1 < static_cast<double>(same.size()) && multiple * lag < 0.75 * static_cast<double>(pulse.size()))
                sum += correlation(multiple * lag), ++count;
        if (count == 0) continue;
        const auto octaves = std::log2(bpm / usual);
        found.push_back({bpm, sum / count * std::exp(-0.5 * octaves * octaves / 0.64), sum / count});
    }
    std::ranges::stable_sort(found, std::ranges::greater{}, &Found::score);
    std::vector<SampleTempo> result;
    std::vector<double> scores;
    for (const auto& candidate : found) {
        if (result.size() == 3 || candidate.regularity < regular) break;
        if (std::ranges::any_of(result, [&](const auto& r) { return std::abs(std::log2(r.bpm / candidate.bpm)) < 0.08; })) continue;
        check_audio_stop(stop);
        // The attacks of the whole range against a click track: strength and phase at the beat and its divisions.
        const auto spectrum = [&](double bpm) {
            std::array<std::complex<double>, 3> sums{};
            for (std::size_t h = 0; h < sums.size(); ++h) {
                const auto turn = -2 * std::numbers::pi * bpm / 60 * static_cast<double>(1 << h) * hop_seconds;
                const std::complex<double> step(std::cos(turn), std::sin(turn));
                std::complex<double> w(1);
                for (std::size_t f = 0; f < pulse.size(); ++f, w *= step) sums[h] += pulse[f] * w;
            }
            return std::abs(sums[0]) + 0.7 * std::abs(sums[1]) + 0.5 * std::abs(sums[2]);
        };
        auto bpm = candidate.bpm;
        const auto precision = std::min(0.5, 6 / seconds); // The peak narrows as the range grows.
        for (auto width = std::max(precision, 0.012 * bpm); width > 0.005; width /= 4) {
            auto best = bpm;
            auto highest = spectrum(bpm);
            for (int i = -6; i <= 6; ++i) {
                const auto tried = bpm + width * i / 6;
                if (const auto value = spectrum(tried); value > highest) highest = value, best = tried;
            }
            bpm = best;
        }
        SampleTempo tempo{bpm, 100 * std::clamp(candidate.regularity, 0.0, 1.0), 0, 0};
        // A loop cut to length says its tempo more exactly than its attacks do.
        const auto beats = seconds * bpm / 60;
        const auto bars = std::round(beats / 4);
        if (bars >= 1 && 4 * bars <= longest_loop && std::abs(beats - 4 * bars) < loop_error) {
            tempo.beats = static_cast<unsigned>(4 * bars);
            tempo.bpm = tempo.beats * 60 / seconds;
        }
        const auto period = 60 / tempo.bpm / hop_seconds;
        double strongest = -1, first = 0, phase = 0;
        for (double offset = 0; offset < period; offset += 0.5) {
            double sum = 0;
            for (auto at = offset; at < static_cast<double>(pulse.size()); at += period) {
                const auto f = static_cast<std::size_t>(at);
                const auto part = at - static_cast<double>(f);
                sum += pulse[f] * (1 - part) + (f + 1 < pulse.size() ? pulse[f + 1] * part : 0);
            }
            if (offset < 2) first = std::max(first, sum);
            if (sum > strongest) strongest = sum, phase = offset;
        }
        // A loop starts on a beat. When the strongest attacks fall halfway, they are bright ones between the beats.
        const bool between = tempo.beats && std::abs(phase - period / 2) < 0.1 * period && first > 0.25 * strongest;
        if (between || period - phase < 2) phase = 0;
        tempo.first_beat = signal.source_frame(phase * hop_seconds);
        const auto score = candidate.score * (tempo.beats ? loop_favor : 1);
        const auto place = std::ranges::upper_bound(scores, score, std::ranges::greater{}) - scores.begin();
        scores.insert(scores.begin() + place, score);
        result.insert(result.begin() + place, tempo);
    }
    return result;
}

} // namespace kj
