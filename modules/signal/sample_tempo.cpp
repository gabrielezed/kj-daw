#include "sample_music.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <numbers>
#include <numeric>

// ADR-063: tempo from classical signal processing. The curve of attacks follows SuperFlux (Böck and Widmer, 2013), the
// choice of beat adds pulse trains (Percival and Tzanetakis, 2014) and the length of loops (Font and Serra, 2016), and a
// moving tempo is followed by local periodicity and dynamic programming (Grosche and Müller, 2011; Ellis, 2007).
namespace kj {

using namespace sample;

namespace {

constexpr double slowest = 50, fastest = 220, usual = 120, usual_song = 100;
constexpr double shortest = 1;                               // Seconds
constexpr double frames_per_minute = 60 / hop_seconds;       // A beat of B BPM lasts this many frames divided by B
constexpr double regular = 0.2;                              // Least correlation between the attacks and themselves one beat later
constexpr double longest_loop = 128, loop_error = 0.1;       // Beats
constexpr double loop_favor = 1.2, train_favor = 0.25, file_favor = 1.5; // Factors of the score
constexpr double octave_choice = 0.45; // Least share of the best score at which the project tempo may pick a half or double

// --- Curves ------------------------------------------------------------------------------------------------------

// Attacks above their local average, so a dense passage does not hide the pulse.
std::vector<double> stand_out(const std::vector<double>& rise) {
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
    return pulse;
}

double spread(const std::vector<double>& values) {
    const auto mean = std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(values.size());
    double sum = 0;
    for (const auto value : values) sum += (value - mean) * (value - mean);
    return std::sqrt(sum / static_cast<double>(values.size()));
}

struct Curves {
    std::vector<double> all, low; // Attacks per frame in every band, and below 150 Hz where kicks and basses play.
};

// The rise of each band over the loudest neighboring band 20 ms before, so vibrato and glides do not count as attacks.
Curves curves(const Signal& signal, const std::vector<double>& level, std::stop_token stop) {
    constexpr std::size_t size = 1024, back = 2;
    constexpr double lowest_hz = 30, low_hz = 150, bands_per_octave = 12;
    const auto window = hann(size);
    const auto bin_hz = signal.rate / static_cast<double>(size);
    std::vector<std::size_t> edges;
    for (double hz = lowest_hz; hz < std::min(10'000.0, signal.rate / 2); hz *= std::exp2(1 / bands_per_octave)) {
        const auto bin = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(hz / bin_hz)));
        if (edges.empty() || bin > edges.back()) edges.push_back(bin);
    }
    const auto bands = edges.size() - 1;
    const auto floor = silence_level(level);
    std::vector<std::complex<double>> spectrum(size);
    std::array<std::vector<double>, back + 1> history;
    for (auto& row : history) row.assign(bands, 0.0);
    Curves result{std::vector<double>(level.size()), std::vector<double>(level.size())};
    for (std::size_t f = 0; f < level.size(); ++f) {
        if (f % 64 == 0) check_audio_stop(stop);
        auto& now = history[f % history.size()];
        if (level[f] < floor) {
            std::ranges::fill(now, 0.0);
            continue;
        }
        const auto first = signal.center(f) - static_cast<std::ptrdiff_t>(size / 2);
        for (std::size_t i = 0; i < size; ++i) spectrum[i] = window[i] * signal.at(first + static_cast<std::ptrdiff_t>(i));
        signal_fft(spectrum);
        const auto& before = history[(f + 1) % history.size()];
        for (std::size_t band = 0; band < bands; ++band) {
            double sum = 0;
            for (auto bin = edges[band]; bin < edges[band + 1]; ++bin) sum += std::abs(spectrum[bin]);
            now[band] = std::log1p(10 * sum);
            auto earlier = before[band];
            if (band > 0) earlier = std::max(earlier, before[band - 1]);
            if (band + 1 < bands) earlier = std::max(earlier, before[band + 1]);
            const auto rise = std::max(0.0, now[band] - earlier);
            result.all[f] += rise;
            if (static_cast<double>(edges[band]) * bin_hz < low_hz) result.low[f] += rise;
        }
    }
    return result;
}

// How much a curve resembles itself after each lag, from 0 to 1.
std::vector<double> self_similarity(std::span<const double> pulse, std::size_t lags, std::stop_token stop) {
    const auto average = std::accumulate(pulse.begin(), pulse.end(), 0.0) / static_cast<double>(pulse.size());
    double energy = 0;
    for (const auto value : pulse) energy += (value - average) * (value - average);
    std::vector<double> same(std::min(pulse.size() - 1, lags) + 1);
    if (!(energy > 0)) return same;
    for (std::size_t lag = 1; lag < same.size(); ++lag) {
        if (lag % 64 == 0) check_audio_stop(stop);
        double sum = 0;
        for (std::size_t f = 0; f + lag < pulse.size(); ++f) sum += (pulse[f] - average) * (pulse[f + lag] - average);
        same[lag] = sum / energy * static_cast<double>(pulse.size()) / static_cast<double>(pulse.size() - lag);
    }
    return same;
}

// Neighboring lags count too, because an attack lands between two frames.
double near(const std::vector<double>& same, double lag) {
    const auto at = static_cast<std::size_t>(std::lround(lag));
    if (at < 2 || at + 1 >= same.size()) return 0;
    return std::max({same[at - 1], same[at], same[at + 1]});
}

double interpolate(const std::vector<double>& curve, double at) {
    if (at < 0 || at >= static_cast<double>(curve.size())) return 0;
    const auto f = static_cast<std::size_t>(at);
    const auto part = at - static_cast<double>(f);
    return curve[f] * (1 - part) + (f + 1 < curve.size() ? curve[f + 1] * part : 0);
}

double comb(const std::vector<double>& curve, double offset, double period) {
    double sum = 0;
    for (auto at = offset; at < static_cast<double>(curve.size()); at += period) sum += interpolate(curve, at);
    return sum;
}

double preference(double bpm, double middle = usual) {
    const auto octaves = std::log2(bpm / middle);
    return std::exp(-0.5 * octaves * octaves / 0.64);
}

// --- Steady tempo ------------------------------------------------------------------------------------------------

struct Candidate {
    SampleTempo tempo;
    double score;
};

struct Rhythm {
    const Signal& signal;
    std::vector<double> pulse, low;
    std::vector<double> same;
    double seconds;

    // The mean similarity after one, two and four beats.
    double regularity(double bpm) const {
        const auto lag = frames_per_minute / bpm;
        double sum = 0, count = 0;
        for (const auto multiple : {1.0, 2.0, 4.0})
            if (multiple * lag + 1 < static_cast<double>(same.size()) && multiple * lag < 0.75 * static_cast<double>(pulse.size()))
                sum += near(same, multiple * lag), ++count;
        return count > 0 ? sum / count : 0;
    }

    // The attacks of the whole range against a click track: strength at the beat and its divisions.
    double click(double bpm) const {
        std::array<std::complex<double>, 3> sums{};
        for (std::size_t h = 0; h < sums.size(); ++h) {
            const auto turn = -2 * std::numbers::pi * bpm / 60 * static_cast<double>(1 << h) * hop_seconds;
            const std::complex<double> step(std::cos(turn), std::sin(turn));
            std::complex<double> w(1);
            for (std::size_t f = 0; f < pulse.size(); ++f, w *= step) sums[h] += pulse[f] * w;
        }
        return std::abs(sums[0]) + 0.7 * std::abs(sums[1]) + 0.5 * std::abs(sums[2]);
    }

    double refine(double bpm) const {
        const auto precision = std::min(0.5, 6 / seconds); // The peak narrows as the range grows.
        for (auto width = std::max(precision, 0.012 * bpm); width > 0.005; width /= 4) {
            auto best = bpm;
            auto highest = click(bpm);
            for (int i = -6; i <= 6; ++i) {
                const auto tried = bpm + width * i / 6;
                if (const auto value = click(tried); value > highest) highest = value, best = tried;
            }
            bpm = best;
        }
        return bpm;
    }

    // Three beats in a bar when accents return after three and not after two or four.
    unsigned bar_beats(double bpm) const {
        const auto lag = frames_per_minute / bpm;
        if (4 * lag + 1 >= static_cast<double>(same.size()) || 4 * lag > 0.75 * static_cast<double>(pulse.size())) return 4;
        const auto three = near(same, 3 * lag);
        return three > near(same, 4 * lag) + 0.1 && three > near(same, 2 * lag) + 0.1 ? 3 : 4;
    }

    // A loop cut to length says its tempo more exactly than its attacks do.
    void fit_length(SampleTempo& tempo) const {
        const auto exact = seconds * tempo.bpm / 60;
        const auto beats = std::round(exact);
        if (beats < 3 || beats > longest_loop || std::abs(exact - beats) >= loop_error) return;
        const auto count = static_cast<unsigned>(beats);
        const bool four = count % 4 == 0, three = count % 3 == 0;
        if (!four && !three) return;
        if (four && three) tempo.beats_per_bar = bar_beats(tempo.bpm);
        else tempo.beats_per_bar = four ? 4 : 3;
        tempo.beats = count;
        tempo.bpm = beats * 60 / seconds;
        tempo.origin = SampleTempoOrigin::length;
    }

    // Where the beats and the bars start. Returns how far the best beat stands out from the others, from 0 to 1.
    double place(SampleTempo& tempo) const {
        const auto period = frames_per_minute / tempo.bpm;
        double strongest = -1, first = 0, phase = 0, total = 0, count = 0;
        for (double offset = 0; offset < period; offset += 0.5) {
            const auto sum = comb(pulse, offset, period);
            total += sum, ++count;
            if (offset < 2) first = std::max(first, sum);
            if (sum > strongest) strongest = sum, phase = offset;
        }
        // A loop starts on a beat. When the strongest attacks fall halfway, they are bright ones between the beats.
        const bool between = tempo.beats && std::abs(phase - period / 2) < 0.1 * period && first > 0.25 * strongest;
        if (between || period - phase < 2) phase = 0;
        tempo.first_beat = tempo.first_bar = signal.source_frame(phase * hop_seconds);
        if (!tempo.beats) {
            // Low sounds mark the first beat of a bar more often than others do.
            double highest = -1;
            for (unsigned beat = 0; beat < tempo.beats_per_bar; ++beat) {
                const auto at = phase + beat * period, bar = tempo.beats_per_bar * period;
                double sum = 0;
                for (const auto lean : {-1.0, 0.0, 1.0}) sum = std::max(sum, comb(low, at + lean, bar) + 0.25 * comb(pulse, at + lean, bar));
                if (sum <= highest * 1.02) continue;
                highest = sum;
                tempo.first_bar = signal.source_frame(at * hop_seconds);
            }
        }
        return strongest > 0 ? std::clamp(1 - total / count / strongest, 0.0, 1.0) : 0;
    }

    Candidate judge(double bpm, double evenness, bool refined = false) const {
        Candidate result{{refined ? bpm : refine(bpm), 100 * std::clamp(evenness, 0.0, 1.0), 0}, evenness * preference(bpm)};
        result.tempo.beats_per_bar = bar_beats(result.tempo.bpm);
        fit_length(result.tempo);
        if (result.tempo.beats) result.score *= loop_favor;
        result.score *= 1 + train_favor * place(result.tempo);
        return result;
    }
};

bool same_tempo(double a, double b, double octaves = 0.08) { return std::abs(std::log2(a / b)) < octaves; }

std::vector<Candidate> steady(const Rhythm& rhythm, std::stop_token stop) {
    struct Found { double bpm, score, regularity; };
    std::vector<Found> found;
    for (double bpm = slowest; bpm <= fastest; bpm *= 1.005)
        if (const auto value = rhythm.regularity(bpm); value > 0) found.push_back({bpm, value * preference(bpm), value});
    std::ranges::stable_sort(found, std::ranges::greater{}, &Found::score);
    std::vector<Candidate> result;
    for (const auto& candidate : found) {
        if (result.size() == 3 || candidate.regularity < regular) break;
        if (std::ranges::any_of(result, [&](const auto& r) { return same_tempo(r.tempo.bpm, candidate.bpm); })) continue;
        check_audio_stop(stop);
        result.push_back(rhythm.judge(candidate.bpm, candidate.regularity));
    }
    return result;
}

// --- Moving tempo ------------------------------------------------------------------------------------------------

constexpr double window_seconds = 6, moving_least = 0.035, moving_regular = 0.3;

// Follows the local beat through the range, then places one beat after another. Unset when the tempo holds still.
std::optional<std::pair<SamplePulse, SampleTempo>> moving(const Signal& signal, const std::vector<double>& pulse, double steadiest,
                                                          std::stop_token stop) {
    constexpr std::size_t width = static_cast<std::size_t>(window_seconds / hop_seconds), hop = 100;
    constexpr double step = 1.0116, change = 0.03; // Tempo bins, and the price of moving by one of them
    if (pulse.size() < 2 * width) return std::nullopt;
    std::vector<double> bpms;
    for (double bpm = slowest; bpm <= fastest; bpm *= step) bpms.push_back(bpm);
    const auto windows = (pulse.size() - width) / hop + 1;
    std::vector<std::vector<double>> local(windows, std::vector<double>(bpms.size()));
    std::vector<std::vector<std::uint16_t>> from(windows, std::vector<std::uint16_t>(bpms.size()));
    std::vector<double> total(bpms.size()), next(bpms.size());
    for (std::size_t w = 0; w < windows; ++w) {
        const auto same = self_similarity(std::span(pulse).subspan(w * hop, width), static_cast<std::size_t>(2 * frames_per_minute / slowest) + 2, stop);
        for (std::size_t b = 0; b < bpms.size(); ++b) {
            const auto lag = frames_per_minute / bpms[b];
            local[w][b] = 0.5 * (near(same, lag) + near(same, 2 * lag));
            const auto low = b > 3 ? b - 3 : 0, high = std::min(bpms.size() - 1, b + 3);
            auto best = low;
            double highest = -1;
            for (auto p = low; p <= high; ++p)
                if (const auto value = total[p] - change * std::abs(static_cast<double>(p) - static_cast<double>(b)); value > highest) highest = value, best = p;
            next[b] = highest + local[w][b] * preference(bpms[b]);
            from[w][b] = static_cast<std::uint16_t>(best);
        }
        std::swap(total, next);
    }
    std::vector<double> path(windows);
    double strength = 0;
    for (auto w = windows, b = static_cast<std::size_t>(std::ranges::max_element(total) - total.begin()); w-- > 0; b = from[w][b])
        path[w] = bpms[b], strength += local[w][b] / static_cast<double>(windows);
    auto sorted = path;
    std::ranges::sort(sorted);
    const auto low = sorted[sorted.size() / 20], high = sorted[sorted.size() - 1 - sorted.size() / 20];
    if (strength < moving_regular || steadiest > 0.75 * strength || high / low < 1 + moving_least) return std::nullopt;

    const auto period = [&](std::size_t f) {
        const auto at = std::clamp((static_cast<double>(f) - static_cast<double>(width) / 2) / hop, 0.0, static_cast<double>(windows - 1));
        return frames_per_minute / interpolate(path, at);
    };
    const auto scale = spread(pulse);
    std::vector<double> reached(pulse.size());
    std::vector<std::int32_t> prior(pulse.size(), -1);
    for (std::size_t f = 0; f < pulse.size(); ++f) {
        if (f % 4096 == 0) check_audio_stop(stop);
        const auto lag = period(f);
        double best = 0;
        for (auto back = static_cast<std::size_t>(lag * 0.7); back <= static_cast<std::size_t>(lag * 1.4) && back <= f; ++back) {
            const auto off = std::log(static_cast<double>(back) / lag);
            if (const auto value = reached[f - back] - 100 * off * off; value > best) best = value, prior[f] = static_cast<std::int32_t>(f - back);
        }
        reached[f] = best + pulse[f] / scale;
    }
    const auto last = pulse.size() - std::min(pulse.size(), static_cast<std::size_t>(period(pulse.size() - 1)));
    std::pair<SamplePulse, SampleTempo> result{{low, high, {}}, {sorted[sorted.size() / 2], 100 * std::clamp(strength, 0.0, 1.0), 0}};
    auto& beats = result.first.beats;
    for (auto f = static_cast<std::int32_t>(std::max_element(reached.begin() + static_cast<std::ptrdiff_t>(last), reached.end()) - reached.begin()); f >= 0;
         f = prior[static_cast<std::size_t>(f)])
        beats.push_back(signal.source_frame((f + 0.5) * hop_seconds));
    std::ranges::reverse(beats);
    if (beats.size() > sample_analysis_max_beats) beats.resize(sample_analysis_max_beats);
    result.second.first_beat = result.second.first_bar = beats.front();
    return result;
}

// --- A voice alone -----------------------------------------------------------------------------------------------

struct Sung {
    double at, length, pitch, weight; // Seconds and MIDI pitch
};

// How far apart the melody repeats itself, in seconds, with how well it does. A verse or chorus returns after whole bars.
std::vector<std::pair<double, double>> repeats(const std::vector<Sung>& notes, double seconds) {
    constexpr double step = 0.05, nearest = 6;
    std::vector<int> pitch(static_cast<std::size_t>(seconds / step) + 1, -1);
    for (const auto& note : notes)
        for (auto i = static_cast<std::size_t>(note.at / step); i < std::min(pitch.size(), static_cast<std::size_t>((note.at + note.length) / step)); ++i)
            pitch[i] = static_cast<int>(std::lround(note.pitch));
    std::vector<double> alike(pitch.size());
    for (auto lag = static_cast<std::size_t>(nearest / step); lag < pitch.size() * 3 / 4; ++lag) {
        double same = 0, count = 0;
        for (std::size_t i = 0; i + lag < pitch.size(); ++i) {
            if (pitch[i] < 0 && pitch[i + lag] < 0) continue;
            ++count;
            same += pitch[i] >= 0 && pitch[i] == pitch[i + lag];
        }
        if (count * step > 4) alike[lag] = same / count;
    }
    std::vector<std::pair<double, double>> result;
    for (int i = 0; i < 6; ++i) {
        const auto best = std::ranges::max_element(alike);
        if (*best < 0.35) break;
        const auto at = best - alike.begin();
        result.emplace_back(static_cast<double>(at) * step, *best);
        std::fill(alike.begin() + std::max<std::ptrdiff_t>(0, at - 20), alike.begin() + std::min<std::ptrdiff_t>(std::ssize(alike), at + 21), 0.0);
    }
    return result;
}

// The grid on which the notes of a voice fall best. Singers move around the beat, so this only ever proposes.
std::vector<Candidate> sung(const Signal& signal, const SampleAnalysis& heard, double seconds) {
    constexpr std::size_t fewest = 12;
    constexpr double surest = 50; // Percent
    std::vector<Sung> notes;
    for (const auto& segment : heard.notes.segments) {
        if (segment.kind != SampleSegmentKind::note) continue;
        const auto at = static_cast<double>(segment.frames.start - signal.start) / signal.source_rate;
        const auto length = static_cast<double>(segment.frames.end - segment.frames.start) / signal.source_rate;
        const bool opens = std::ranges::any_of(heard.cuts.phrases, [&](const auto& phrase) {
            return segment.frames.start < phrase.start + signal.source_rate / 5 && segment.frames.end > phrase.start;
        });
        notes.push_back({at, length, segment.note + segment.cents / 100, (0.5 + std::min(1.0, length)) * (opens ? 1.5 : 1)});
    }
    if (notes.size() < fewest) return {};
    const auto returns = repeats(notes, seconds);
    double weight = 0;
    for (const auto& note : notes) weight += note.weight;
    const auto alignment = [&](double bpm) {
        // On beats, half beats and quarters. Chance alone gives about 1 / sqrt(notes).
        double total = 0;
        for (const auto& [division, share] : {std::pair{1.0, 0.45}, std::pair{2.0, 0.4}, std::pair{4.0, 0.15}}) {
            std::complex<double> sum{};
            for (const auto& note : notes) sum += std::polar(note.weight, 2 * std::numbers::pi * note.at * bpm * division / 60);
            total += share * std::abs(sum) / weight;
        }
        if (returns.empty()) return total;
        double bars = 0, all = 0;
        for (const auto& [distance, alike] : returns) {
            bars += alike * std::cos(2 * std::numbers::pi * distance * bpm / 240);
            all += alike;
        }
        return total + 0.25 * std::max(0.0, bars / all);
    };
    std::vector<std::pair<double, double>> found;
    const auto step = std::min(0.1, 6 / seconds);
    for (double bpm = 60; bpm <= 180; bpm += step) found.emplace_back(alignment(bpm) * std::sqrt(preference(bpm, usual_song)), bpm);
    std::ranges::sort(found, std::ranges::greater{});
    std::vector<Candidate> result;
    const auto chance = 1 / std::sqrt(static_cast<double>(notes.size()));
    for (const auto& [score, bpm] : found) {
        if (result.size() == 3 || score < 1.5 * chance) break;
        if (std::ranges::any_of(result, [&](const auto& r) { return same_tempo(r.tempo.bpm, bpm, 0.02); })) continue;
        SampleTempo tempo{bpm, std::min(surest, 100 * std::max(0.0, score - chance)), 0};
        tempo.origin = SampleTempoOrigin::voice;
        const auto period = 60 / bpm;
        const auto phase_of = [&](double span, double division) {
            std::complex<double> sum{};
            for (const auto& note : notes) sum += std::polar(note.weight, 2 * std::numbers::pi * note.at * division / span);
            const auto turn = std::arg(sum) / (2 * std::numbers::pi);
            return (turn < 0 ? turn + 1 : turn) * span / division;
        };
        // The half beat is where most notes agree. Heavier notes then say which half is the beat, and which beat the bar.
        const auto half = phase_of(period, 2);
        const auto held = [&](double offset, double span) {
            double sum = 0;
            for (const auto& note : notes) {
                const auto turns = (note.at - offset) / span;
                const auto off = (turns - std::round(turns)) * span / 0.06;
                sum += note.weight * std::exp(-0.5 * off * off);
            }
            return sum;
        };
        const auto beat = held(half, period) >= held(half + period / 2, period) ? half : half + period / 2;
        auto bar = beat;
        for (int i = 1; i < 4; ++i)
            if (held(beat + i * period, 4 * period) > held(bar, 4 * period)) bar = beat + i * period;
        tempo.first_beat = signal.source_frame(std::fmod(beat, period) * 1.0);
        tempo.first_bar = signal.source_frame(bar);
        result.push_back({tempo, score});
    }
    return result;
}

} // namespace

// --- What the file says ------------------------------------------------------------------------------------------

std::vector<double> sample_tempo_hints(std::string_view name, std::span<const std::uint8_t> file) {
    std::vector<double> result;
    const auto add = [&](double bpm) {
        if (bpm >= 40 && bpm <= 260 && std::ranges::none_of(result, [&](double known) { return std::abs(known - bpm) < 0.01; })) result.push_back(bpm);
    };
    const auto digit = [&](std::size_t i) { return i < name.size() && std::isdigit(static_cast<unsigned char>(name[i])); };
    const auto letter = [&](std::size_t i) { return i < name.size() && std::isalpha(static_cast<unsigned char>(name[i])); };
    const auto is_bpm = [&](std::size_t i) {
        constexpr std::string_view word = "bpm";
        if (i + word.size() > name.size()) return false;
        for (std::size_t k = 0; k < word.size(); ++k)
            if (std::tolower(static_cast<unsigned char>(name[i + k])) != word[k]) return false;
        return true;
    };
    const auto gap = [&](std::size_t i) { return i < name.size() && (name[i] == ' ' || name[i] == '_' || name[i] == '-'); };
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (!digit(i) || (i > 0 && (digit(i - 1) || name[i - 1] == '.'))) continue;
        auto end = i;
        double value = 0;
        while (digit(end)) value = 10 * value + (name[end++] - '0');
        if (end < name.size() && name[end] == '.' && digit(end + 1))
            for (double unit = 0.1; digit(++end); unit /= 10) value += unit * (name[end] - '0');
        const bool after = is_bpm(end) || (gap(end) && is_bpm(end + 1));
        const bool before = (i >= 3 && is_bpm(i - 3)) || (i >= 4 && gap(i - 1) && is_bpm(i - 4));
        // A bare number of a tempo's size is a hint too: sample packs name loops `Break_174_Am`. The audio decides.
        const bool bare = value >= 60 && value <= 200 && !letter(end) && (i == 0 || !letter(i - 1));
        if (after || before || bare) add(value);
        i = end;
    }
    // RIFF chunks: a four-letter name, a little-endian size, then the data, padded to an even length.
    const auto u32 = [&](std::size_t at) {
        return std::uint32_t{file[at]} | std::uint32_t{file[at + 1]} << 8 | std::uint32_t{file[at + 2]} << 16 | std::uint32_t{file[at + 3]} << 24;
    };
    if (file.size() < 12 || std::memcmp(file.data(), "RIFF", 4) != 0 || std::memcmp(file.data() + 8, "WAVE", 4) != 0) return result;
    for (std::size_t at = 12; at + 8 <= file.size();) {
        const std::size_t size = u32(at + 4);
        if (size > file.size() - at - 8) break;
        if (size >= 24 && std::memcmp(file.data() + at, "acid", 4) == 0) {
            const auto bpm = std::bit_cast<float>(u32(at + 8 + 20));
            const bool one_shot = (u32(at + 8) & 1) != 0;
            if (!one_shot && std::isfinite(bpm)) add(bpm);
        }
        at += 8 + size + size % 2;
    }
    return result;
}

SamplePosition sample_position(const SampleGrid& grid, std::uint64_t frame, unsigned rate) {
    const auto beats = (static_cast<double>(frame) - static_cast<double>(grid.first_beat)) / rate * grid.bpm / 60;
    // A frame is a rounded beat, so a cut placed on beat 1 must not read as the end of the bar before.
    const auto bar = std::floor((beats + 1e-3) / grid.beats_per_bar);
    return {static_cast<std::int64_t>(bar) + 1, std::max(1.0, beats - bar * grid.beats_per_bar + 1)};
}

void sample::tempo(SampleAnalysis& heard, const Signal& signal, const std::vector<double>& level, const SampleContext& context,
                   std::stop_token stop) {
    heard.grid = context.grid;
    const auto seconds = static_cast<double>(signal.size()) / signal.rate;
    if (seconds < shortest) return;
    auto rise = curves(signal, level, stop);
    Rhythm rhythm{signal, stand_out(rise.all), stand_out(rise.low), {}, seconds};
    if (!(spread(rhythm.pulse) > 0)) return;
    rhythm.same = self_similarity(rhythm.pulse, static_cast<std::size_t>(4 * frames_per_minute / slowest) + 2, stop);
    auto found = steady(rhythm, stop);

    double steadiest = 0;
    for (const auto& candidate : found) steadiest = std::max(steadiest, candidate.tempo.confidence / 100);
    if (std::ranges::none_of(found, [](const auto& c) { return c.tempo.beats != 0; }))
        if (auto followed = moving(signal, rhythm.pulse, steadiest, stop)) {
            heard.pulse = std::move(followed->first);
            heard.tempos = {followed->second};
            return;
        }
    if (found.empty() && heard.notes.texture == SampleTexture::single) found = sung(signal, heard, seconds);

    // What the file says counts only when the audio supports it: the same tempo, or a beat nearly as regular as the best.
    for (const auto hint : context.hints) {
        const auto known = std::ranges::find_if(found, [&](const auto& c) { return std::abs(c.tempo.bpm / hint - 1) < 0.015; });
        if (known != found.end()) {
            known->score *= file_favor;
            if (!known->tempo.beats) known->tempo.bpm = hint, rhythm.place(known->tempo);
            known->tempo.origin = SampleTempoOrigin::file;
        } else if (const auto evenness = rhythm.regularity(hint); evenness >= std::max(regular, 0.6 * steadiest)) {
            found.push_back(rhythm.judge(hint, evenness, true));
            found.back().score *= file_favor;
            found.back().tempo.origin = SampleTempoOrigin::file;
        }
    }
    std::ranges::stable_sort(found, std::ranges::greater{}, &Candidate::score);
    // Half, double and the beat itself fit about as well. In a project the one that needs the least stretching is meant.
    if (context.project_bpm && found.size() > 1 && found.front().tempo.origin != SampleTempoOrigin::file) {
        const auto distance = [&](const Candidate& c) { return std::abs(std::log2(c.tempo.bpm / *context.project_bpm)); };
        auto best = found.begin();
        for (auto it = found.begin() + 1; it != found.end(); ++it) {
            const auto octaves = std::abs(std::log2(it->tempo.bpm / found.front().tempo.bpm));
            if (std::abs(octaves - 1) < 0.02 && it->score > octave_choice * found.front().score && distance(*it) < distance(*best) - 0.05) best = it;
        }
        std::rotate(found.begin(), best, best + 1);
    }
    if (found.size() > 3) found.resize(3);
    for (const auto& candidate : found) heard.tempos.push_back(candidate.tempo);
}

} // namespace kj
