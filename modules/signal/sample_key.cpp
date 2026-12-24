#include "sample_music.hpp"

#include <algorithm>
#include <numbers>
#include <numeric>

namespace kj {

using namespace sample;

namespace {

using PitchClasses = std::array<double, 12>;

// Pitch-class profiles of Temperley (Music and Probability, 2007), from the tonic up.
constexpr std::array<PitchClasses, 2> profiles{{{5, 2, 3.5, 2, 4.5, 4, 2, 4.5, 2, 3.5, 1.5, 4}, {5, 2, 3.5, 4.5, 2, 4, 2, 4.5, 3.5, 2, 1.5, 4}}};
constexpr double clear_match = 0.5, ambiguous_margin = 10, sure_notes = 24; // Correlation, points of score, notes

// Evidence of a melody, in points. The weights were chosen on folk songs with a known key.
constexpr double sounding_points = 75;                      // Pitch classes by duration
constexpr double last_tonic = 15, last_chord_tone = 4;      // The note that ends the section
constexpr double rest_tonic = 5, rest_fifth = 10, rest_third = 7; // Long notes and notes before a pause
constexpr double fall_to_tonic = 8;                         // From the fifth to the tonic
constexpr double minor_points = 3;                          // Minor songs fit their profile less closely
constexpr double pause = 0.15, release = 0.05, longest_note = 1; // Seconds; `release` after the last note
constexpr double melody_share = 80;                         // Percent of clear pitch; below it, other parts matter too

// What sounds from one moment to the next. A melody has one entry per note, other sounds one per spectrum.
struct Moment {
    double start, end; // Seconds
    PitchClasses weights;
    int note{-1}; // Pitch class of a melody note
};

struct KeyIndex {
    int tonic;
    std::size_t scale;
};
constexpr KeyIndex key_at(std::size_t index) { return {static_cast<int>(index % 12), index / 12}; }

double match(const PitchClasses& weights, KeyIndex key) {
    const auto& profile = profiles[key.scale];
    const auto profile_mean = std::accumulate(profile.begin(), profile.end(), 0.0) / 12;
    const auto mean = std::accumulate(weights.begin(), weights.end(), 0.0) / 12;
    double both = 0, a = 0, b = 0;
    for (std::size_t i = 0; i < 12; ++i) {
        const auto x = weights[(i + static_cast<std::size_t>(key.tonic)) % 12] - mean, y = profile[i] - profile_mean;
        both += x * y;
        a += x * x;
        b += y * y;
    }
    return a > 0 ? both / std::sqrt(a * b) : 0;
}

struct Evidence {
    std::array<double, 24> scores{};
    double match{}; // Correlation of the best key
};

// `end` is where the section ends. A note that fades before it is an ending, one cut short is not.
Evidence weigh(std::span<const Moment> moments, double end, bool melody) {
    PitchClasses sounding{}, rests{};
    std::array<PitchClasses, 12> falls{};
    double rested = 0, moved = 0;
    std::vector<double> lengths;
    for (const auto& moment : moments) {
        const auto length = std::min(moment.end - moment.start, longest_note);
        for (std::size_t i = 0; i < 12; ++i) sounding[i] += length * moment.weights[i];
        lengths.push_back(moment.end - moment.start);
    }
    bool closed = false;
    if (melody) {
        std::ranges::sort(lengths);
        const auto usual = std::midpoint(lengths[(lengths.size() - 1) / 2], lengths[lengths.size() / 2]);
        for (std::size_t i = 0; i < moments.size(); ++i) {
            const auto& moment = moments[i];
            const auto length = moment.end - moment.start;
            const bool last = i + 1 == moments.size();
            const auto gap = (last ? end : moments[i + 1].start) - moment.end;
            const bool rest = gap >= (last ? release : pause);
            if (last) closed = rest;
            // Later rests say more, because a melody often sets out before it settles.
            const auto weight = ((length > 1.4 * usual ? std::min(2.0, length / usual - 1) : 0) + (rest ? 1 : 0)) *
                                (0.5 + static_cast<double>(i + 1) / static_cast<double>(moments.size()));
            rests[static_cast<std::size_t>(moment.note)] += weight;
            rested += weight;
            if (last || rest || moments[i + 1].note == moment.note) continue;
            const auto next = std::min(moments[i + 1].end - moments[i + 1].start, longest_note);
            falls[static_cast<std::size_t>(moment.note)][static_cast<std::size_t>(moments[i + 1].note)] += next;
            moved += next;
        }
    }
    Evidence result;
    for (std::size_t k = 0; k < result.scores.size(); ++k) {
        const auto key = key_at(k);
        const auto fit = match(sounding, key);
        result.match = std::max(result.match, fit);
        if (!melody) {
            result.scores[k] = 100 * fit;
            continue;
        }
        const auto tonic = static_cast<std::size_t>(key.tonic), third = (tonic + (key.scale ? 3 : 4)) % 12, fifth = (tonic + 7) % 12;
        auto points = sounding_points * fit + (key.scale ? minor_points : 0);
        if (rested > 0) points += (rest_tonic * rests[tonic] + rest_fifth * rests[fifth] + rest_third * rests[third]) / rested;
        if (moved > 0) points += fall_to_tonic * falls[fifth][tonic] / moved;
        const auto last = static_cast<std::size_t>(moments.back().note);
        if (closed) points += last == tonic ? last_tonic : last == third || last == fifth ? last_chord_tone : 0;
        result.scores[k] = points;
    }
    for (auto& score : result.scores) score = std::clamp(score, 0.0, 100.0);
    return result;
}

std::vector<SampleKey> ranked(const std::array<double, 24>& scores) {
    std::vector<SampleKey> keys;
    for (std::size_t k = 0; k < scores.size(); ++k) keys.push_back({key_at(k).tonic, static_cast<SampleScale>(key_at(k).scale), scores[k]});
    std::ranges::stable_sort(keys, std::ranges::greater{}, &SampleKey::score);
    return keys;
}
// A few notes fit many keys by chance, so they need a wider margin.
bool close(const std::vector<SampleKey>& keys, std::size_t moments, bool melody) {
    const auto doubt = melody ? std::clamp(sure_notes / static_cast<double>(moments), 1.0, 2.0) : 1.0;
    return keys[1].score > keys[0].score - ambiguous_margin * doubt;
}

// --- Changes of key ----------------------------------------------------------------------------------------------
// The most likely sequence of keys, where each moment is drawn from the profile of its key and a change has a price.
constexpr double melody_change = 2, sound_change = 6; // Seconds of evidence, in natural logarithms
constexpr double shortest_section = 5;                // Seconds

struct Span {
    std::size_t first, last;
};

std::vector<Span> key_spans(std::span<const Moment> moments, double change) {
    std::array<PitchClasses, 24> likely{};
    for (std::size_t k = 0; k < likely.size(); ++k) {
        const auto key = key_at(k);
        const auto& profile = profiles[key.scale];
        const auto sum = std::accumulate(profile.begin(), profile.end(), 0.0);
        for (std::size_t i = 0; i < 12; ++i) likely[k][(i + static_cast<std::size_t>(key.tonic)) % 12] = std::log(profile[i] / sum);
    }
    std::array<double, 24> total{};
    std::vector<std::array<std::uint8_t, 24>> from(moments.size());
    for (std::size_t m = 0; m < moments.size(); ++m) {
        const auto best = static_cast<std::size_t>(std::ranges::max_element(total) - total.begin());
        const auto changed = total[best] - change;
        const auto length = std::min(moments[m].end - moments[m].start, longest_note);
        for (std::size_t k = 0; k < total.size(); ++k) {
            from[m][k] = static_cast<std::uint8_t>(total[k] >= changed ? k : best);
            total[k] = std::max(total[k], changed);
            for (std::size_t i = 0; i < 12; ++i) total[k] += length * moments[m].weights[i] * likely[k][i];
        }
    }
    auto key = static_cast<std::size_t>(std::ranges::max_element(total) - total.begin());
    std::vector<Span> spans{{moments.size(), moments.size()}};
    for (auto m = moments.size(); m-- > 0;) {
        spans.back().first = m;
        const std::size_t before = from[m][key];
        if (m > 0 && before != key) spans.push_back({m, m});
        key = before;
    }
    std::ranges::reverse(spans);
    // A passing colour is not a new key.
    for (std::size_t i = 0; spans.size() > 1 && i < spans.size();) {
        if (moments[spans[i].last - 1].end - moments[spans[i].first].start >= shortest_section) {
            ++i;
            continue;
        }
        if (i == 0) spans[1].first = spans[0].first;
        else spans[i - 1].last = spans[i].last;
        spans.erase(spans.begin() + static_cast<std::ptrdiff_t>(i));
    }
    return spans;
}

// --- Spectrum ----------------------------------------------------------------------------------------------------
// Spectral peaks from 80 Hz to 2 kHz, folded into pitch classes. This also hears chords and mixes.
constexpr std::size_t key_window = 8192, lobe_reach = 9; // Bins
constexpr double lowest_hz = 80, highest_hz = 2000, peak_below = 0.03; // Relative to the frame's strongest peak
constexpr double tonal_share = 0.35; // Least share of the spectrum's power held by its peaks

struct Heard {
    std::vector<Moment> moments;
    double tuning{}; // Semitones
    bool tonal{};
};

Heard hear(const Signal& signal, std::stop_token stop) {
    struct Peak {
        std::size_t moment;
        double pitch, weight;
    };
    const auto window = hann(key_window);
    std::vector<std::complex<double>> spectrum(key_window);
    std::vector<double> power(key_window / 2);
    std::vector<Peak> peaks;
    const auto bin_hz = signal.rate / static_cast<double>(key_window);
    const auto first = static_cast<std::size_t>(lowest_hz / bin_hz), last = static_cast<std::size_t>(highest_hz / bin_hz);
    double x = 0, y = 0, tonal = 0, total = 0, loudest = 0;
    Heard result;
    const auto step = static_cast<std::ptrdiff_t>(key_window / 2);
    for (auto start = -step / 2; start < signal.size(); start += step) {
        check_audio_stop(stop);
        double energy = 0;
        for (std::size_t i = 0; i < key_window; ++i) {
            const auto sample = window[i] * signal.at(start + static_cast<std::ptrdiff_t>(i));
            spectrum[i] = sample;
            energy += sample * sample;
        }
        loudest = std::max(loudest, energy);
        if (energy < loudest * 1e-4 || energy < 1e-3) continue; // 40 dB under the loudest so far, or near silence
        signal_fft(spectrum);
        double strongest = 0;
        for (std::size_t bin = first - lobe_reach; bin <= last + lobe_reach; ++bin) {
            power[bin] = std::norm(spectrum[bin]);
            if (bin >= first && bin <= last) strongest = std::max(strongest, power[bin]), total += power[bin] / energy;
        }
        const auto begin = static_cast<double>(start + step / 2) / signal.rate;
        result.moments.push_back({begin, begin + static_cast<double>(step) / signal.rate, {}});
        for (auto bin = first; bin <= last; ++bin) {
            if (power[bin] < power[bin - 1] || power[bin] <= power[bin + 1] || power[bin] < strongest * peak_below * peak_below) continue;
            const auto a = std::log(power[bin - 1] + 1e-30), b = std::log(power[bin] + 1e-30), c = std::log(power[bin + 1] + 1e-30);
            const auto curve = a - 2 * b + c;
            const auto pitch = semitones((static_cast<double>(bin) + (curve < 0 ? 0.5 * (a - c) / curve : 0)) * bin_hz);
            const auto weight = std::sqrt(power[bin] / strongest);
            // Most of the power around a tone lies in its main lobe, a little wider with vibrato. Noise spreads evenly.
            double lobe = 0, around = 0;
            for (auto near = bin - lobe_reach; near <= bin + lobe_reach; ++near) {
                around += power[near];
                if (near + 3 >= bin && near <= bin + 3) lobe += power[near];
            }
            if (lobe < 0.6 * around) continue;
            tonal += lobe / energy;
            peaks.push_back({result.moments.size() - 1, pitch, weight});
            x += weight * std::cos(2 * std::numbers::pi * pitch);
            y += weight * std::sin(2 * std::numbers::pi * pitch);
        }
    }
    if (peaks.empty()) return result;
    result.tonal = tonal >= total * tonal_share;
    result.tuning = std::atan2(y, x) / (2 * std::numbers::pi);
    double sum = 0;
    for (const auto& peak : peaks) {
        // A partial also speaks for the notes whose second to fourth harmonic it could be.
        for (int harmonic = 1; harmonic <= 4; ++harmonic) {
            const auto pitch = peak.pitch - result.tuning - 12 * std::log2(harmonic);
            const auto distance = pitch - std::round(pitch);
            const auto weight = peak.weight * std::pow(0.5, harmonic - 1) * std::exp(-0.5 * distance * distance / 0.04);
            result.moments[peak.moment].weights[static_cast<std::size_t>((std::lround(pitch) % 12 + 12) % 12)] += weight;
            sum += weight;
        }
    }
    // Loudness within the sample is kept: a moment weighs as much as its peaks, 1 on average.
    const auto average = sum / static_cast<double>(result.moments.size());
    for (auto& moment : result.moments)
        for (auto& weight : moment.weights) weight /= average;
    return result;
}

} // namespace

SampleKeys sample::keys(const Signal& signal, const SampleNotes& notes, std::stop_token stop) {
    auto heard = hear(signal, stop);
    const bool melody = notes.texture == SampleTexture::single && notes.pitched >= melody_share &&
                        std::ranges::any_of(notes.segments, [](const auto& s) { return s.kind == SampleSegmentKind::note; });
    if (melody) {
        heard.moments.clear();
        const auto seconds = [&](std::uint64_t frame) { return static_cast<double>(frame - signal.start) / signal.source_rate; };
        for (const auto& segment : notes.segments) {
            if (segment.kind != SampleSegmentKind::note) continue;
            Moment moment{seconds(segment.frames.start), seconds(segment.frames.end), {}, segment.note % 12};
            moment.weights[static_cast<std::size_t>(moment.note)] = 1;
            heard.moments.push_back(moment);
        }
    }
    SampleKeys result;
    if (heard.moments.empty() || (!melody && !heard.tonal)) return result;
    const auto end = static_cast<double>(signal.end - signal.start) / signal.source_rate;
    const auto whole = weigh(heard.moments, end, melody);
    if (whole.match < clear_match) return result;
    result.tuning = 100 * heard.tuning;
    for (const auto& moment : heard.moments)
        for (std::size_t i = 0; i < 12; ++i) result.pitch_classes[i] += (moment.end - moment.start) * moment.weights[i];
    result.scores = whole.scores;
    result.candidates = ranked(whole.scores);
    result.ambiguous = close(result.candidates, heard.moments.size(), melody);
    const auto spans = key_spans(heard.moments, melody ? melody_change : sound_change);
    for (std::size_t i = 0; i < spans.size(); ++i) {
        const auto next = i + 1 < spans.size() ? heard.moments[spans[i + 1].first].start : end;
        const auto part = weigh(std::span(heard.moments).subspan(spans[i].first, spans[i].last - spans[i].first), next, melody);
        const auto keys = ranked(spans.size() == 1 ? whole.scores : part.scores);
        const FrameRange frames{i == 0 ? signal.start : result.sections.back().frames.end, i + 1 < spans.size() ? signal.source_frame(next) : signal.end};
        if (!result.sections.empty() && result.sections.back().key.tonic == keys[0].tonic && result.sections.back().key.scale == keys[0].scale)
            result.sections.back().frames.end = frames.end;
        else
            result.sections.push_back({frames, keys[0], close(keys, spans[i].last - spans[i].first, melody)});
    }
    result.candidates.resize(6);
    return result;
}

SampleKeys detect_sample_keys(const SampleView& view, std::stop_token stop) {
    const auto signal = prepare(view, stop);
    return keys(signal, notes(signal, levels(signal, stop), stop), stop);
}

std::string sample_key_name(int tonic, SampleScale scale) {
    constexpr std::array names{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return std::string(names[static_cast<std::size_t>(tonic)]) + (scale == SampleScale::major ? " major" : " minor");
}

std::optional<SampleTransposition> suggest_transposition(const SampleKeys& keys, int tonic, SampleScale scale) {
    if (keys.candidates.empty()) return std::nullopt;
    // Moving the sample up is the same as looking for a lower key in it.
    const auto moved = [&](int semitones) {
        return keys.scores[static_cast<std::size_t>(((tonic - semitones) % 12 + 12) % 12) + 12 * static_cast<std::size_t>(scale)];
    };
    std::optional<SampleTransposition> best;
    double highest = 0;
    for (const auto shift : {0, 1, -1, 2, -2, 3, -3, 4, -4, 5, -5, 6}) {
        const auto value = moved(shift) - 0.5 * std::abs(shift); // Between equal keys the smaller move sounds better.
        if (best && value <= highest) continue;
        highest = value;
        best = SampleTransposition{shift, -keys.tuning, moved(shift), moved(0)};
    }
    return best;
}

} // namespace kj
