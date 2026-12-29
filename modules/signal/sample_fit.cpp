#include "sample_signal.hpp"

#include <kj/sample_fit.hpp>

#include <algorithm>
#include <numbers>
#include <numeric>

namespace kj {

using namespace sample;

namespace {

// --- Spectra -----------------------------------------------------------------------------------------------------

constexpr std::size_t window_size = 8192, lobe = 3, surround = 9; // Bins
constexpr double lowest_hz = 50, highest_hz = 5000, faintest = 0.02; // `faintest` relative to the frame's strongest partial
constexpr double tonal_share = 0.35;                                 // Least share of the power that partials hold
constexpr std::size_t most_partials = 24;

struct Frame {
    std::vector<FitPartial> partials;
    bool tonal{};
};

std::vector<Frame> listen(const Signal& signal, std::stop_token stop) {
    const auto window = hann(window_size);
    std::vector<std::complex<double>> spectrum(window_size);
    std::vector<double> power(window_size / 2);
    const auto bin_hz = signal.rate / static_cast<double>(window_size);
    const auto first = std::max(surround + 1, static_cast<std::size_t>(lowest_hz / bin_hz));
    const auto last = std::min(power.size() - surround - 2, static_cast<std::size_t>(highest_hz / bin_hz));
    const auto step = signal.rate / fit_spectra_per_second;
    std::vector<Frame> frames(static_cast<std::size_t>(std::ceil(static_cast<double>(signal.size()) / step)));
    double loudest = 0;
    std::vector<double> energies(frames.size());
    for (std::size_t f = 0; f < frames.size(); ++f) {
        check_audio_stop(stop);
        const auto start = static_cast<std::ptrdiff_t>((static_cast<double>(f) + 0.5) * step) - static_cast<std::ptrdiff_t>(window_size / 2);
        for (std::size_t i = 0; i < window_size; ++i) {
            const auto sample = window[i] * signal.at(start + static_cast<std::ptrdiff_t>(i));
            spectrum[i] = sample;
            energies[f] += sample * sample;
        }
        loudest = std::max(loudest, energies[f]);
        if (energies[f] < 1e-3) continue;
        signal_fft(spectrum);
        double strongest = 0, total = 0, tonal = 0;
        for (auto bin = first - surround; bin <= last + surround; ++bin) {
            power[bin] = std::norm(spectrum[bin]);
            if (bin >= first && bin <= last) strongest = std::max(strongest, power[bin]), total += power[bin];
        }
        auto& partials = frames[f].partials;
        for (auto bin = first; bin <= last; ++bin) {
            if (power[bin] < power[bin - 1] || power[bin] <= power[bin + 1] || power[bin] < strongest * faintest * faintest) continue;
            double inner = 0, around = 0;
            for (auto near = bin - surround; near <= bin + surround; ++near) {
                around += power[near];
                if (near + lobe >= bin && near <= bin + lobe) inner += power[near];
            }
            if (inner < 0.6 * around) continue;
            const auto a = std::log(power[bin - 1] + 1e-30), b = std::log(power[bin] + 1e-30), c = std::log(power[bin + 1] + 1e-30);
            const auto curve = a - 2 * b + c;
            tonal += inner;
            partials.push_back({(static_cast<double>(bin) + (curve < 0 ? 0.5 * (a - c) / curve : 0)) * bin_hz, std::sqrt(power[bin])});
        }
        frames[f].tonal = tonal >= tonal_share * total;
        std::ranges::sort(partials, std::ranges::greater{}, &FitPartial::amplitude);
        if (partials.size() > most_partials) partials.resize(most_partials);
    }
    for (std::size_t f = 0; f < frames.size(); ++f)
        if (energies[f] < loudest * 1e-4) frames[f] = {}; // 40 dB under the loudest
    return frames;
}

// The notes of one frame: the strongest harmonic series, then the strongest in what it leaves, up to five.
std::vector<FitPartial> chord(std::vector<FitPartial> partials) {
    constexpr std::size_t most = 5, harmonics = 8;
    constexpr double left_over = 0.25, weakest = 0.3, near = 0.03;
    std::vector<FitPartial> result;
    if (partials.empty()) return result;
    const auto strongest = partials.front().amplitude;
    double leading = 0;
    const auto harmonic_of = [&](double base, std::size_t number) {
        const auto hz = base * static_cast<double>(number);
        auto best = partials.end();
        for (auto it = partials.begin(); it != partials.end(); ++it)
            if (std::abs(it->hz / hz - 1) < near && (best == partials.end() || it->amplitude > best->amplitude)) best = it;
        return best;
    };
    while (result.size() < most) {
        double highest = 0, base = 0;
        for (const auto& candidate : partials) {
            if (candidate.hz > 1400 || candidate.amplitude < 0.1 * strongest) continue;
            double sum = 0;
            for (std::size_t h = 1; h <= harmonics; ++h)
                if (const auto found = harmonic_of(candidate.hz, h); found != partials.end())
                    sum += found->amplitude * std::pow(0.8, static_cast<double>(h - 1));
            if (sum > highest) highest = sum, base = candidate.hz;
        }
        if (!(highest > 0) || highest < weakest * leading) break;
        if (result.empty()) leading = highest;
        result.push_back({base, highest / leading});
        for (std::size_t h = 1; h <= harmonics; ++h)
            if (const auto found = harmonic_of(base, h); found != partials.end()) found->amplitude *= left_over;
    }
    return result;
}

void place(FitSound& sound, double at, std::vector<Frame>& frames) {
    const auto first = static_cast<std::size_t>(std::lround(at * fit_spectra_per_second));
    if (sound.spectra.size() < first + frames.size()) sound.spectra.resize(first + frames.size());
    for (std::size_t f = 0; f < frames.size(); ++f) {
        auto& there = sound.spectra[first + f];
        if (there.empty()) there = std::move(frames[f].partials);
        else there.insert(there.end(), frames[f].partials.begin(), frames[f].partials.end());
    }
}

void tune(FitSound& sound, double pitch, double weight) {
    sound.tuning_x += weight * std::cos(2 * std::numbers::pi * pitch);
    sound.tuning_y += weight * std::sin(2 * std::numbers::pi * pitch);
}

} // namespace

double FitSound::tuning() const { return 100 * std::atan2(tuning_y, tuning_x) / (2 * std::numbers::pi); }

bool FitSound::tuned() const {
    double weight = 0;
    for (const auto& note : notes) weight += (note.end - note.start) * note.strength;
    return weight > 0 && std::hypot(tuning_x, tuning_y) > 0.5 * weight;
}

void hear_fit_partials(FitSound& sound, const SampleView& view, double at, std::stop_token stop) {
    auto frames = listen(prepare(view, stop), stop);
    place(sound, at, frames);
}

bool hear_fit(FitSound& sound, const SampleView& view, double at, bool single_voice, std::uint64_t track, double strength, std::stop_token stop) {
    const auto signal = prepare(view, stop);
    const auto level = levels(signal, stop);
    if (*std::ranges::max_element(level) < silence_floor) return false;
    auto frames = listen(signal, stop);
    const auto add = [&](double start, double end, double pitch, double loudness) {
        sound.notes.push_back({at + start, at + end, pitch, strength * loudness, track});
        tune(sound, pitch, (end - start) * strength * loudness);
    };
    bool pitched = false;
    if (single_voice) {
        const auto heard = notes(signal, level, stop);
        if (heard.texture == SampleTexture::single) {
            for (const auto& segment : heard.segments) {
                if (segment.kind != SampleSegmentKind::note) continue;
                const auto seconds = [&](std::uint64_t frame) { return static_cast<double>(frame - signal.start) / signal.source_rate; };
                add(seconds(segment.frames.start), seconds(segment.frames.end), segment.note + segment.cents / 100, 1);
                pitched = true;
            }
        }
    }
    if (!pitched) {
        const auto sounding = std::ranges::count_if(frames, [](const auto& frame) { return !frame.partials.empty(); });
        const auto tonal = std::ranges::count_if(frames, &Frame::tonal);
        if (tonal == 0 || 2 * tonal < sounding) return false;
        std::vector<std::vector<FitPartial>> chords;
        double x = 0, y = 0;
        for (const auto& frame : frames) {
            chords.push_back(frame.tonal ? chord(frame.partials) : std::vector<FitPartial>{});
            for (const auto& note : chords.back()) {
                x += note.amplitude * std::cos(2 * std::numbers::pi * semitones(note.hz));
                y += note.amplitude * std::sin(2 * std::numbers::pi * semitones(note.hz));
            }
        }
        const auto offset = std::atan2(y, x) / (2 * std::numbers::pi);
        // Two frames in a row make a note. One alone is a stray partial.
        std::array<std::size_t, 128> began{};
        std::array<double, 128> loudness{};
        std::array<bool, 128> on{};
        for (std::size_t f = 0; f <= chords.size(); ++f) {
            std::array<double, 128> now{};
            if (f < chords.size())
                for (const auto& note : chords[f]) {
                    const auto key = static_cast<std::size_t>(std::clamp(std::lround(semitones(note.hz) - offset), 0L, 127L));
                    now[key] = std::max(now[key], note.amplitude);
                }
            for (std::size_t key = 0; key < now.size(); ++key) {
                if (now[key] > 0) {
                    if (!on[key]) on[key] = true, began[key] = f, loudness[key] = 0;
                    loudness[key] = std::max(loudness[key], now[key]);
                } else if (on[key]) {
                    on[key] = false;
                    if (f - began[key] < 2) continue;
                    add(static_cast<double>(began[key]) / fit_spectra_per_second, static_cast<double>(f) / fit_spectra_per_second,
                        static_cast<double>(key) + offset, std::min(1.0, loudness[key]));
                    pitched = true;
                }
            }
        }
    }
    if (pitched) place(sound, at, frames);
    return pitched;
}

// --- Comparison --------------------------------------------------------------------------------------------------

namespace {

constexpr double clash_weight = 0.55, scale_weight = 0.25, rough_weight = 0.20;
constexpr double many_clashes = 0.30, far_outside = 0.35; // Shares at which a measure costs its whole weight
constexpr double fits_clashes = 0.10, fits_inside = 0.85, bad_clashes = 0.22, bad_inside = 0.65;
constexpr double worth_moving = 8, near_tie = 4, move_price = 0.5; // Points of score, and points per semitone
constexpr double held = 0.35;             // Seconds. Shorter contacts are passing notes
constexpr double least_together = 0.5;    // Seconds of notes on both sides

// How much two notes this many semitones apart rub. A semitone does most, a major seventh much less.
double rub(int distance) {
    switch (std::abs(distance)) {
    case 1: return 1;
    case 13: case 25: return 0.7;
    case 11: case 23: return 0.35;
    default: return 0;
    }
}

struct Contact {
    std::size_t sample, base;
    double start, end, weight;
    int distance; // Sample over base, in semitones
};

struct Pitches {
    std::vector<int> sample, base; // Whole notes after each side's tuning
};

Pitches whole_notes(const FitSound& sample, const FitSound& base) {
    const auto round = [](const FitSound& sound) {
        const auto offset = sound.tuned() ? sound.tuning() / 100 : 0;
        std::vector<int> result;
        for (const auto& note : sound.notes) result.push_back(static_cast<int>(std::lround(note.pitch - offset)));
        return result;
    };
    return {round(sample), round(base)};
}

std::vector<Contact> contacts(const FitSound& sample, const FitSound& base, const Pitches& pitches, const std::function<double(double)>& accent) {
    std::vector<std::size_t> order(base.notes.size());
    std::iota(order.begin(), order.end(), std::size_t{});
    std::ranges::sort(order, {}, [&](std::size_t i) { return base.notes[i].start; });
    double longest = 0;
    for (const auto& note : base.notes) longest = std::max(longest, note.end - note.start);
    std::vector<Contact> result;
    for (std::size_t i = 0; i < sample.notes.size(); ++i) {
        const auto& note = sample.notes[i];
        auto from = std::ranges::lower_bound(order, note.start - longest, {}, [&](std::size_t j) { return base.notes[j].start; });
        for (; from != order.end() && base.notes[*from].start < note.end; ++from) {
            const auto& other = base.notes[*from];
            const auto start = std::max(note.start, other.start), end = std::min(note.end, other.end);
            if (end <= start) continue;
            result.push_back({i, *from, start, end, std::min(1.0, (end - start) / held) * other.strength * accent(start),
                              pitches.sample[i] - pitches.base[*from]});
        }
    }
    return result;
}

// Two partials beat when they fall in one critical band (Plomp and Levelt, 1965), here with the curve that Parncutt
// gave to the model of Hutchinson and Knopoff (1978). Only pairs across the two sounds count.
std::array<double, fit_shifts> roughness(const FitSound& sample, const FitSound& base, double cents, std::stop_token stop) {
    std::array<double, fit_shifts> result{}, factor{};
    for (std::size_t s = 0; s < fit_shifts; ++s) factor[s] = std::exp2((static_cast<double>(s) - fit_reach + cents / 100) / 12);
    double total = 0;
    for (std::size_t f = 0; f < std::min(sample.spectra.size(), base.spectra.size()); ++f) {
        if (f % 64 == 0) check_audio_stop(stop);
        for (const auto& a : sample.spectra[f])
            for (const auto& b : base.spectra[f]) {
                const auto weight = a.amplitude * b.amplitude;
                total += weight;
                const auto apart = std::abs(std::log2(a.hz / b.hz));
                if (apart > 0.5 + 0.5) continue; // Beyond reach at every shift
                for (std::size_t s = 0; s < fit_shifts; ++s) {
                    const auto hz = a.hz * factor[s];
                    const auto y = std::abs(hz - b.hz) / (1.72 * std::pow(0.5 * (hz + b.hz), 0.65));
                    if (y >= 1.2) continue;
                    const auto curve = std::numbers::e * (y / 0.25) * std::exp(-y / 0.25);
                    result[s] += weight * curve * curve;
                }
            }
    }
    if (total > 0)
        for (auto& value : result) value /= total;
    return result;
}

FitAnswer judge(const FitShift& shift) {
    if (shift.clashes > 100 * bad_clashes || shift.inside < 100 * bad_inside) return FitAnswer::many_clashes;
    return shift.clashes < 100 * fits_clashes && shift.inside >= 100 * fits_inside ? FitAnswer::fits : FitAnswer::some_clashes;
}

} // namespace

std::vector<FitClash> find_clashes(const FitSound& sample, const FitSound& base, int semitones, const std::function<double(double)>& accent,
                                   std::size_t* total) {
    const auto pitches = whole_notes(sample, base);
    std::vector<FitClash> result;
    for (const auto& contact : contacts(sample, base, pitches, accent)) {
        const auto strength = contact.weight * rub(contact.distance + semitones);
        if (strength < 0.15) continue;
        result.push_back({contact.start, contact.end, pitches.sample[contact.sample] + semitones, pitches.base[contact.base],
                          base.notes[contact.base].track, 100 * std::min(1.0, strength)});
    }
    if (total) *total = result.size();
    if (result.size() > fit_max_clashes) {
        std::ranges::stable_sort(result, std::ranges::greater{}, [](const auto& c) { return c.strength * std::min(2.0, c.end - c.start); });
        result.resize(fit_max_clashes);
    }
    std::ranges::stable_sort(result, {}, &FitClash::start);
    return result;
}

SampleFit compare_fit(const FitSound& sample, const FitSound& base, const std::function<double(double)>& accent, std::stop_token stop) {
    SampleFit result;
    if (sample.notes.empty()) return result.gap = FitGap::sample_unpitched, result;
    if (base.notes.empty()) return result.gap = FitGap::base_unpitched, result;
    const auto pitches = whole_notes(sample, base);
    const auto meeting = contacts(sample, base, pitches, accent);
    double together = 0;
    for (const auto& contact : meeting) together += contact.end - contact.start;
    if (together < least_together) return result.gap = FitGap::apart, result;

    result.sample_tuning = sample.tuned() ? sample.tuning() : 0;
    result.base_tuning = base.tuned() ? base.tuning() : 0;
    if (sample.tuned() && base.tuned()) result.cents = std::remainder(result.base_tuning - result.sample_tuning, 100.0);

    std::array<double, 12> sung{}, played{};
    const auto classes = [](const FitSound& sound, const std::vector<int>& notes, std::array<double, 12>& into) {
        for (std::size_t i = 0; i < notes.size(); ++i)
            into[static_cast<std::size_t>((notes[i] % 12 + 12) % 12)] += (sound.notes[i].end - sound.notes[i].start) * sound.notes[i].strength;
    };
    classes(sample, pitches.sample, sung);
    classes(base, pitches.base, played);
    const auto all = std::accumulate(sung.begin(), sung.end(), 0.0);
    result.base_scales = fit_sample_scales(played);

    // A note that sounds against several notes of the base clashes at most once with all of itself.
    std::vector<double> length(sample.notes.size());
    double sounding = 0;
    for (const auto& contact : meeting) length[contact.sample] = sample.notes[contact.sample].end - sample.notes[contact.sample].start;
    for (std::size_t i = 0; i < length.size(); ++i) sounding += length[i] * sample.notes[i].strength;
    const auto rough = roughness(sample, base, result.cents.value_or(0), stop);
    const auto [smoothest, roughest] = std::ranges::minmax(rough);
    for (std::size_t s = 0; s < fit_shifts; ++s) {
        auto& shift = result.shifts[s];
        shift.semitones = static_cast<int>(s) - fit_reach;
        std::vector<double> rubbing(sample.notes.size());
        for (const auto& contact : meeting) rubbing[contact.sample] += (contact.end - contact.start) * contact.weight * rub(contact.distance + shift.semitones);
        double clashing = 0;
        for (std::size_t i = 0; i < rubbing.size(); ++i) clashing += std::min(rubbing[i], length[i]) * sample.notes[i].strength;
        clashing /= sounding;
        double inside = 0;
        for (const auto& scale : result.base_scales) {
            const auto notes = sample_scale_notes(scale.root, scale.harmonic_minor);
            double sum = 0;
            for (int i = 0; i < 12; ++i)
                if (notes >> ((i + shift.semitones + 12) % 12) & 1) sum += sung[static_cast<std::size_t>(i)];
            inside = std::max(inside, sum / all * scale.inside / result.base_scales.front().inside);
        }
        if (result.base_scales.empty()) inside = 1; // A base outside every scale says nothing about scales.
        const auto spread = roughest > 0 ? (roughest - smoothest) / roughest : 0;
        const auto relative = roughest > smoothest ? (rough[s] - smoothest) / (roughest - smoothest) : 0;
        shift.clashes = 100 * clashing;
        shift.inside = 100 * inside;
        shift.roughness = roughest > 0 ? 100 * rough[s] / roughest : 0;
        shift.score = 100 * (1 - clash_weight * std::min(1.0, clashing / many_clashes) - scale_weight * std::min(1.0, (1 - inside) / far_outside) -
                             rough_weight * relative * std::min(1.0, 2 * spread));
    }
    const auto& now = result.shifts[fit_reach];
    result.answer = judge(now);
    if (result.answer != FitAnswer::fits) {
        auto order = result.shifts;
        const auto value = [](const FitShift& shift) { return shift.score - move_price * std::abs(shift.semitones); };
        std::ranges::stable_sort(order, std::ranges::greater{}, value);
        for (const auto& shift : order) {
            if (result.proposals.size() == 3 || value(shift) < value(order.front()) - 3 * near_tie) break;
            if (shift.semitones != 0 && shift.score >= now.score + worth_moving && judge(shift) <= result.answer) result.proposals.push_back(shift.semitones);
        }
        if (result.proposals.size() > 1) {
            const auto score = [&](std::size_t i) { return value(result.shifts[static_cast<std::size_t>(result.proposals[i] + fit_reach)]); };
            result.close = score(1) > score(0) - near_tie;
        }
    }
    result.clashes = find_clashes(sample, base, 0, accent, &result.total_clashes);
    return result;
}

// --- Rhythm comparison (ADR-110) ---------------------------------------------------------------------------------

namespace {

struct RhythmHit {
    double seconds{};
    double beat{};
    double weight{};
};

struct SwingEstimate {
    RhythmSubdivision subdivision{RhythmSubdivision::none};
    std::optional<double> percent;
};

double weighted_median(std::vector<std::pair<double, double>>& entries) {
    if (entries.empty()) return 50.0;
    std::ranges::sort(entries, {}, &std::pair<double, double>::first);
    double total_w = 0.0;
    for (const auto& [val, w] : entries) total_w += w;
    if (!(total_w > 0.0)) return entries[entries.size() / 2].first;
    double acc = 0.0;
    for (const auto& [val, w] : entries) {
        acc += w;
        if (acc >= 0.5 * total_w) return val;
    }
    return entries.back().first;
}

SwingEstimate measure_swing(const std::vector<RhythmHit>& hits) {
    std::vector<std::pair<double, double>> sixteenth_ratios;
    std::vector<std::pair<double, double>> eighth_ratios;
    std::size_t first_half_16th = 0;
    for (const auto& hit : hits) {
        double phase = hit.beat - std::floor(hit.beat);
        if (phase > 0.94) phase = 0.0;
        if (phase >= 0.16 && phase <= 0.42) {
            ++first_half_16th;
            sixteenth_ratios.emplace_back(std::clamp(100.0 * (phase / 0.5), 40.0, 80.0), hit.weight);
        } else if (phase >= 0.66 && phase <= 0.92) {
            sixteenth_ratios.emplace_back(std::clamp(100.0 * ((phase - 0.5) / 0.5), 40.0, 80.0), hit.weight);
        }
        if (phase >= 0.42 && phase <= 0.78) {
            eighth_ratios.emplace_back(std::clamp(100.0 * phase, 40.0, 80.0), hit.weight);
        }
    }
    if (first_half_16th >= 2 && sixteenth_ratios.size() >= 2)
        return {RhythmSubdivision::sixteenth, weighted_median(sixteenth_ratios)};
    if (eighth_ratios.size() >= 2)
        return {RhythmSubdivision::eighth, weighted_median(eighth_ratios)};
    return {};
}

double distance_to_grid(double beat, const SwingEstimate& grid) {
    double phase = beat - std::floor(beat);
    if (phase < 0.0) phase += 1.0;
    const double swing_ratio = grid.percent ? (*grid.percent / 100.0) : 0.5;
    std::array<double, 5> positions{0.0, 1.0, 0.5, 0.25, 0.75};
    std::size_t count = 5;
    if (grid.subdivision == RhythmSubdivision::eighth) {
        positions = {0.0, swing_ratio, 1.0, 0.0, 0.0};
        count = 3;
    } else if (grid.subdivision == RhythmSubdivision::sixteenth) {
        positions = {0.0, 0.5 * swing_ratio, 0.5, 0.5 + 0.5 * swing_ratio, 1.0};
        count = 5;
    }
    double nearest_dist = 1.0;
    for (std::size_t idx = 0; idx < count; ++idx)
        nearest_dist = std::min(nearest_dist, std::abs(phase - positions[idx]));
    return nearest_dist;
}

double measure_alignment(const std::vector<RhythmHit>& sample_hits, const std::vector<RhythmHit>& base_hits,
                         const SwingEstimate& base_grid) {
    double weighted_sum = 0.0, total_w = 0.0;
    for (const auto& s_hit : sample_hits) {
        double min_sec = 1e9;
        for (const auto& b_hit : base_hits)
            min_sec = std::min(min_sec, std::abs(s_hit.seconds - b_hit.seconds));
        double hit_score = 0.0;
        if (min_sec <= 0.020) {
            hit_score = 1.0;
        } else if (min_sec <= 0.065) {
            hit_score = std::max(0.0, 1.0 - (min_sec - 0.020) / 0.045);
        } else if (min_sec < 0.095) {
            hit_score = ((min_sec - 0.065) / 0.030) * 0.75;
        } else {
            // Interlocking hit sitting in its own space: judge against the base's pulse/swing grid.
            const double grid_err = distance_to_grid(s_hit.beat, base_grid);
            hit_score = grid_err <= 0.045 ? 0.90 : std::max(0.25, 0.90 - (grid_err - 0.045) * 4.0);
        }
        weighted_sum += hit_score * s_hit.weight;
        total_w += s_hit.weight;
    }
    return total_w > 0.0 ? 100.0 * (weighted_sum / total_w) : 0.0;
}

struct BandFrames {
    std::vector<std::array<double, 3>> power; // low, mid, high
    double rms{};
};

BandFrames measure_bands(const Signal& sig, std::stop_token stop) {
    constexpr std::size_t fft_size = 2048;
    const auto win = hann(fft_size);
    const double step_samples = sig.rate * 0.020; // 20 ms hop
    const auto num_frames = static_cast<std::size_t>(std::ceil(static_cast<double>(sig.size()) / std::max(1.0, step_samples)));
    const double bin_width = sig.rate / static_cast<double>(fft_size);
    const auto b_low0 = std::max<std::size_t>(1, static_cast<std::size_t>(std::floor(20.0 / bin_width)));
    const auto b_mid0 = std::max(b_low0 + 1, static_cast<std::size_t>(std::lround(200.0 / bin_width)));
    const auto b_high0 = std::max(b_mid0 + 1, static_cast<std::size_t>(std::lround(2500.0 / bin_width)));
    const auto b_end = std::min(fft_size / 2, static_cast<std::size_t>(std::lround(16000.0 / bin_width)));

    BandFrames out;
    out.power.resize(num_frames);
    std::vector<std::complex<double>> buf(fft_size);
    double sum_total = 0.0;
    std::size_t active_count = 0;
    for (std::size_t f = 0; f < num_frames; ++f) {
        if (f % 64 == 0) check_audio_stop(stop);
        const auto center_idx = static_cast<std::ptrdiff_t>((static_cast<double>(f) + 0.5) * step_samples);
        const auto origin = center_idx - static_cast<std::ptrdiff_t>(fft_size / 2);
        double energy = 0.0;
        for (std::size_t i = 0; i < fft_size; ++i) {
            const double val = win[i] * sig.at(origin + static_cast<std::ptrdiff_t>(i));
            buf[i] = val;
            energy += val * val;
        }
        if (energy < 1e-6) continue;
        signal_fft(buf);
        std::array<double, 3> p{};
        for (std::size_t bin = b_low0; bin < b_end; ++bin) {
            const double mag2 = std::norm(buf[bin]);
            if (bin < b_mid0) p[0] += mag2;
            else if (bin < b_high0) p[1] += mag2;
            else p[2] += mag2;
        }
        const double tot = p[0] + p[1] + p[2];
        if (tot > 0.0) {
            out.power[f] = p;
            sum_total += tot;
            ++active_count;
        }
    }
    out.rms = active_count > 0 ? std::sqrt(sum_total / static_cast<double>(active_count)) : 0.0;
    return out;
}

} // namespace

RhythmFit compare_rhythm_fit(const SampleView& sample, const SampleView& base,
                             const std::function<double(double)>& beat_at, std::stop_token stop) {
    RhythmFit out;
    if (sample.interleaved.empty() || base.interleaved.empty() || sample.range.end <= sample.range.start ||
        base.range.end <= base.range.start)
        return out;

    const auto to_hits = [&](const SampleView& view) {
        const auto cuts = detect_sample_attacks(view, stop);
        std::vector<RhythmHit> hits;
        hits.reserve(cuts.size());
        for (const auto& cut : cuts) {
            if (cut.strength < 12.0) continue;
            const double sec = static_cast<double>(cut.frame - view.range.start) / static_cast<double>(view.rate);
            const double beat = beat_at ? beat_at(sec) : sec * 2.0;
            hits.push_back({sec, beat, 0.25 + 0.75 * (cut.strength / 100.0)});
        }
        return hits;
    };

    const auto sample_hits = to_hits(sample);
    const auto base_hits = to_hits(base);
    out.sample_hits = sample_hits.size();
    out.base_hits = base_hits.size();
    if (sample_hits.size() < 2 || base_hits.size() < 2) return out;

    const auto s_swing = measure_swing(sample_hits);
    const auto b_swing = measure_swing(base_hits);
    out.sample_swing = s_swing.percent;
    out.base_swing = b_swing.percent;
    if (s_swing.subdivision == b_swing.subdivision) {
        out.subdivision = s_swing.subdivision;
        if (s_swing.percent && b_swing.percent)
            out.swing_difference = std::abs(*s_swing.percent - *b_swing.percent);
    } else if (s_swing.subdivision != RhythmSubdivision::none && b_swing.subdivision != RhythmSubdivision::none) {
        out.subdivision = s_swing.subdivision;
        // A 16th-note groove keeps straight 8ths (50%), so it only conflicts with an 8th-note groove that is itself swung.
        const double eighth_val = s_swing.subdivision == RhythmSubdivision::eighth ? *s_swing.percent : *b_swing.percent;
        out.swing_difference = std::abs(eighth_val - 50.0) > 4.0 ? std::abs(eighth_val - 50.0) : 0.0;
    } else {
        out.subdivision = s_swing.subdivision != RhythmSubdivision::none ? s_swing.subdivision : b_swing.subdivision;
    }

    out.alignment = measure_alignment(sample_hits, base_hits, b_swing);

    const auto s_sig = prepare(sample, stop);
    const auto b_sig = prepare(base, stop);
    const auto s_bands = measure_bands(s_sig, stop);
    const auto b_bands = measure_bands(b_sig, stop);
    const auto common_frames = std::min(s_bands.power.size(), b_bands.power.size());
    std::array<double, 3> overlap{};
    double sample_activity = 0.0;
    if (s_bands.rms > 0.0 && b_bands.rms > 0.0) {
        for (std::size_t f = 0; f < common_frames; ++f) {
            const auto& sp = s_bands.power[f];
            const auto& bp = b_bands.power[f];
            const double st = sp[0] + sp[1] + sp[2];
            const double bt = bp[0] + bp[1] + bp[2];
            if (!(st > 0.0)) continue;
            const double sa = std::min(1.0, std::sqrt(st) / s_bands.rms);
            sample_activity += sa;
            if (!(bt > 0.0)) continue;
            const double ba = std::min(1.0, std::sqrt(bt) / b_bands.rms);
            for (std::size_t b = 0; b < 3; ++b)
                overlap[b] += std::min(sa * (sp[b] / st), ba * (bp[b] / bt));
        }
    }
    if (sample_activity > 0.0) {
        out.bands.low = 100.0 * overlap[0] / sample_activity;
        out.bands.mid = 100.0 * overlap[1] / sample_activity;
        out.bands.high = 100.0 * overlap[2] / sample_activity;
        out.crowding = std::clamp(out.bands.low + out.bands.mid + out.bands.high, 0.0, 100.0);
        if (out.crowding >= 30.0) {
            const double strongest_band = std::max({out.bands.low, out.bands.mid, out.bands.high});
            if (strongest_band == out.bands.low) out.crowded_band = RhythmBand::low;
            else if (strongest_band == out.bands.mid) out.crowded_band = RhythmBand::mid;
            else out.crowded_band = RhythmBand::high;
        }
    }

    const double swing_component = out.swing_difference ? std::max(0.0, 1.0 - *out.swing_difference / 18.0) : 1.0;
    out.score = std::clamp(45.0 * (out.alignment / 100.0) + 30.0 * swing_component + 25.0 * (1.0 - out.crowding / 100.0),
                           0.0, 100.0);

    if ((out.swing_difference && *out.swing_difference >= 6.0) || out.alignment < 65.0)
        out.answer = RhythmFitAnswer::off_groove;
    else if (out.crowding >= 55.0)
        out.answer = RhythmFitAnswer::crowded;
    else
        out.answer = RhythmFitAnswer::sits_well;
    return out;
}

} // namespace kj
