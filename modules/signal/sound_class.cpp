#include "sound_class.hpp"

#include "sample_signal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

// The rules and the confidences come from recorded and rendered sounds of known classes. docs/verification/sound-tags.md
// names them and gives the results on other collections.
namespace kj::sample {
namespace {

constexpr double hop = 0.010, window = 0.020, longest_read = 30; // Seconds
constexpr double strong_attack = 30, clear_attack = 50;          // Percent
constexpr std::array band_edges{60.0, 120.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0};
constexpr double highest_hz = 20'000;
using Bands = std::array<double, band_edges.size() + 1>;

struct Frame {
    Bands bands{};
    double power{}, pitch{}, flatness{}; // `pitch` is the center of the spectrum, as log2 of its frequency in Hz.
};

// Times are in seconds, frequencies in octaves (log2 of Hz), levels in dB. A share is a part of the whole power.
struct Shape {
    double length;
    double rise, middle;           // From the start to the loudest moment, and to the center of the energy
    double fall20, fall30;         // From the loudest moment until the sound stays 20 and 30 dB below it
    double range;                  // Between the quiet and the loud moments
    double center, center_low, center_high, flatness, flatness_low, flatness_high; // Median, 10% and 90% over time
    double change;                 // How much the spectrum moves from frame to frame
    double tone;                   // Share of the 40 strongest partials
    double peak_start, peak_body, peak_end; // The strongest frequency in the first 30 ms, after 60 and after 150 ms
    Bands start, whole;            // Shares of the first 40 ms and of the whole sound
    int bursts;                    // Hits within the first 60 ms, as in a clap
    std::size_t attacks, clear;    // Strong and very strong attacks
    double steady{}, note{};       // Part of the sound that its longest note lasts, and that note
    double pitched{};
    std::size_t notes{};
};

std::vector<float> mono_of(const SampleView& view, std::size_t frames) {
    std::vector<float> mono(frames);
    double mean = 0;
    for (std::size_t i = 0; i < frames; ++i) {
        for (unsigned c = 0; c < view.channels; ++c) mono[i] += view.interleaved[(static_cast<std::size_t>(view.range.start) + i) * view.channels + c] / static_cast<float>(view.channels);
        mean += mono[i];
    }
    for (auto& sample : mono) sample -= static_cast<float>(mean / static_cast<double>(frames));
    return mono;
}

std::size_t power_of_two(double least) {
    std::size_t size = 256;
    while (static_cast<double>(size) < least) size *= 2;
    return size;
}

// The powers of the bins of `width` samples from `first`, which can lie outside the sound.
std::vector<double> powers(std::span<const float> mono, std::ptrdiff_t first, std::span<const double> shape, std::size_t size) {
    std::vector<std::complex<double>> values(size);
    for (std::size_t i = 0; i < shape.size(); ++i) {
        const auto at = first + static_cast<std::ptrdiff_t>(i);
        if (at >= 0 && at < static_cast<std::ptrdiff_t>(mono.size())) values[i] = shape[i] * static_cast<double>(mono[static_cast<std::size_t>(at)]);
    }
    signal_fft(values);
    std::vector<double> result(size / 2);
    for (std::size_t i = 1; i < result.size(); ++i) result[i] = std::norm(values[i]);
    return result;
}

Frame frame_of(std::span<const double> power, double bin_hz) {
    constexpr double silence = 1e-12, flat_from = 300, flat_to = 12'000;
    Frame frame;
    double logs = 0, sum = 0, count = 0;
    std::size_t band = 0;
    for (std::size_t i = 1; i < power.size(); ++i) {
        const auto hz = static_cast<double>(i) * bin_hz, value = power[i] + silence;
        if (hz > highest_hz) break;
        while (band < band_edges.size() && hz >= band_edges[band]) ++band;
        frame.bands[band] += value;
        frame.power += value;
        frame.pitch += value * std::log2(hz);
        if (hz > flat_from && hz < flat_to) logs += std::log(value), sum += value, ++count;
    }
    frame.pitch /= frame.power;
    frame.flatness = count > 0 ? std::exp(logs / count) / (sum / count) : 0;
    return frame;
}

double part(std::vector<double> values, double share) {
    if (values.empty()) return 0;
    const auto at = values.begin() + static_cast<std::ptrdiff_t>(share * static_cast<double>(values.size() - 1));
    std::ranges::nth_element(values, at);
    return *at;
}

Bands shares(std::span<const Frame> frames) {
    Bands result{};
    double sum = 0;
    for (const auto& frame : frames) {
        for (std::size_t b = 0; b < result.size(); ++b) result[b] += frame.bands[b];
        sum += frame.power;
    }
    for (auto& share : result) share /= std::max(sum, 1e-12);
    return result;
}

double strongest(std::span<const float> mono, double first, double seconds, unsigned rate) {
    const auto size = power_of_two(0.15 * rate);
    const auto shape = hann(std::min(size, static_cast<std::size_t>(seconds * rate)));
    const auto power = powers(mono, std::lround(first * rate), shape, size);
    const auto bin = std::max<std::ptrdiff_t>(1, std::ranges::max_element(power) - power.begin());
    return std::log2(static_cast<double>(bin) * rate / static_cast<double>(size));
}

double partials(std::span<const float> mono, double first, unsigned rate) {
    const auto size = power_of_two(0.09 * rate);
    const auto shape = hann(size);
    double sum = 0, count = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        auto power = powers(mono, std::lround(first * rate) + static_cast<std::ptrdiff_t>(i * size / 2), shape, size);
        const auto total = [&] { double all = 0; for (const auto value : power) all += value; return all; };
        const auto whole = total();
        if (whole < 1e-6) continue;
        std::ranges::nth_element(power, power.begin() + 40, std::ranges::greater{});
        power.resize(40);
        sum += total() / whole;
        ++count;
    }
    return count > 0 ? sum / count : 0;
}

// Counts how often the energy of the slope falls and rises again, in steps of 1 ms.
int bursts_from(std::span<const float> mono, double first, unsigned rate) {
    const auto step = std::max<std::size_t>(1, rate / 1000);
    const auto start = static_cast<std::size_t>(std::max(0.0, first - 0.010) * rate);
    std::array<double, 70> energy{}, smooth{};
    for (std::size_t i = 0; i < energy.size() * step; ++i) {
        const auto at = start + i;
        if (at == 0 || at >= mono.size()) continue;
        const double slope = mono[at] - mono[at - 1];
        energy[i / step] += slope * slope;
    }
    for (std::size_t i = 0; i < energy.size(); ++i) {
        const auto low = i ? i - 1 : 0, high = std::min(i + 1, energy.size() - 1);
        for (auto k = low; k <= high; ++k) smooth[i] += energy[k] / static_cast<double>(high - low + 1);
    }
    const auto loudest = std::ranges::max(smooth);
    double turn = 0;
    bool up = false;
    int count = 0;
    for (const auto value : smooth) {
        if (!up && value > 0.15 * loudest && value > 2.5 * turn) up = true, turn = value, ++count;
        else if (!up) turn = std::min(turn, value);
        else if (value > turn) turn = value;
        else if (value < 0.4 * turn) up = false, turn = value;
    }
    return count;
}

Shape measure(const SampleView& view, const SampleNotes& notes, std::span<const SampleCut> attacks, std::stop_token stop) {
    const auto rate = view.rate;
    const auto length = static_cast<std::size_t>(view.range.end - view.range.start);
    const auto mono = mono_of(view, std::min(length, static_cast<std::size_t>(longest_read * rate)));
    const auto size = power_of_two(window * rate);
    const auto shape = hann(size);
    const auto step = std::max<std::size_t>(1, static_cast<std::size_t>(hop * rate));
    std::vector<Frame> frames(std::max<std::size_t>(1, mono.size() / step));
    for (std::size_t f = 0; f < frames.size(); ++f) {
        if (f % 64 == 0) check_audio_stop(stop);
        const auto first = static_cast<std::ptrdiff_t>(f * step + step / 2) - static_cast<std::ptrdiff_t>(size / 2);
        frames[f] = frame_of(powers(mono, first, shape, size), static_cast<double>(rate) / static_cast<double>(size));
    }
    const auto loudest = static_cast<std::size_t>(std::ranges::max_element(frames, {}, &Frame::power) - frames.begin());
    const auto top = frames[loudest].power;
    const auto from = [&](double share) { return static_cast<std::size_t>(std::ranges::find_if(frames, [&](const Frame& frame) { return frame.power >= share * top; }) - frames.begin()); };
    const auto fall = [&](double share) {
        auto last = frames.size();
        while (last > loudest + 1 && frames[last - 1].power <= share * top) --last;
        return static_cast<double>(last - loudest) * hop;
    };
    const auto onset = from(1e-2);
    auto start = onset;
    while (start > 0 && frames[start - 1].power > 1e-4 * top) --start;

    Shape result{};
    result.length = static_cast<double>(length) / rate;
    result.rise = static_cast<double>(loudest - start) * hop;
    result.fall20 = fall(1e-2);
    result.fall30 = fall(1e-3);
    double energy = 0, moment = 0, change = 0;
    std::vector<double> centers, flatness, levels;
    for (std::size_t f = 0; f < frames.size(); ++f) {
        const auto& frame = frames[f];
        energy += frame.power;
        moment += frame.power * static_cast<double>(f) * hop;
        if (frame.power <= 1e-3 * top) continue;
        centers.push_back(frame.pitch);
        flatness.push_back(frame.flatness);
        levels.push_back(decibels(frame.power));
        if (f == 0) continue;
        double moved = 0, all = 0;
        for (std::size_t b = 0; b < frame.bands.size(); ++b) {
            const auto before = std::sqrt(frames[f - 1].bands[b]), now = std::sqrt(frame.bands[b]);
            moved += std::abs(now - before);
            all += now + before;
        }
        change += moved / all;
    }
    result.middle = moment / energy - static_cast<double>(start) * hop;
    result.range = part(levels, 0.9) - part(levels, 0.1);
    result.change = change / static_cast<double>(levels.size());
    result.center = part(centers, 0.5), result.center_low = part(centers, 0.1), result.center_high = part(centers, 0.9);
    result.flatness = part(flatness, 0.5), result.flatness_low = part(flatness, 0.1), result.flatness_high = part(flatness, 0.9);
    result.whole = shares(frames);
    result.start = shares(std::span(frames).subspan(onset, std::min<std::size_t>(4, frames.size() - onset)));
    const auto at = static_cast<double>(onset * step) / rate;
    result.peak_start = strongest(mono, at, 0.03, rate);
    result.peak_body = strongest(mono, at + 0.06, 0.08, rate);
    result.peak_end = strongest(mono, at + 0.15, 0.15, rate);
    result.tone = partials(mono, at + 0.02, rate);
    result.bursts = bursts_from(mono, static_cast<double>(start * step) / rate, rate);

    const auto read = view.range.start + mono.size();
    for (const auto& attack : attacks) {
        if (attack.frame >= read) continue;
        result.attacks += attack.strength >= strong_attack;
        result.clear += attack.strength >= clear_attack;
    }
    result.pitched = notes.pitched;
    for (const auto& segment : notes.segments) {
        if (segment.kind != SampleSegmentKind::note) continue;
        ++result.notes;
        const auto share = static_cast<double>(segment.frames.end - segment.frames.start) / static_cast<double>(length);
        if (share > result.steady) result.steady = share, result.note = segment.note + segment.cents / 100;
    }
    return result;
}

SoundSource answer(SoundFamily family, unsigned confidence) { return {Tag{family, confidence, TagOrigin::detected}, {}}; }
SoundSource answer(SoundFamily family, unsigned confidence, SoundClass source, unsigned source_confidence) {
    return {Tag{family, confidence, TagOrigin::detected}, Tag{source, source_confidence, TagOrigin::detected}};
}

SoundSource decide(const Shape& s) {
    using enum SoundClass;
    using enum SoundFamily;
    const auto low = s.start[0] + s.start[1]; // Below 120 Hz
    const bool several = s.attacks >= 5 && s.middle > 0.35;

    if (s.flatness > 0.1 && s.clear <= 3 && s.middle > 0.45 && s.range < 19) return answer(noise, 90);
    if (several) {
        if (s.clear >= 4 && s.flatness_high >= 0.15 && s.flatness_low >= 0.02 && s.steady < 0.1 && low >= 0.15) return answer(percussive, 95, drums, 95);
        if (s.flatness_high < 0.02 && s.flatness < 0.002 && s.range > 2.5) {
            if (low >= 0.05 && s.center_high < 7.95) return answer(tonal, 95, bass, 85);
            if (low < 0.05 && s.center > 7.8) return answer(tonal, 95, instrument, 95);
            return answer(tonal, 95);
        }
    }
    // Vowels are clear and consonants are noise, so a voice moves between both.
    if (s.clear >= 2 && s.attacks >= 3 && s.flatness > 0.001 && s.flatness < 0.03 && s.flatness_high > 0.02 && s.flatness_high < 0.25 && s.center > 7.2 && s.center < 9.3 &&
        low < 0.15 && s.range >= 14 && s.pitched >= 15 && s.steady < 0.35 && s.middle >= 0.12 && (s.middle < 1.1 || s.center_high > 8.2))
        return answer(tonal, 95, voice, 95);
    if (several) return {};

    // From here on, one event.
    const bool hit = s.middle < 0.45 && s.rise <= 0.1;
    if (hit && s.peak_body < 6.7 && s.center < 6.9 && s.center_high < 7.6 && low > 0.2) {
        if (s.middle < 0.13 && !(s.steady >= 0.8 && s.middle > 0.08)) {
            if (s.start[4] < 0.011 && s.start[0] >= 0.19 && s.fall30 <= 0.6) return answer(percussive, 95, kick, 90);
            return answer(percussive, 95);
        }
        // The falling pitch of a long kick. A bass keeps its note.
        if (s.peak_start - s.peak_end > 0.5 && s.center_low < 6.1) return answer(percussive, 85, kick, 75);
    }
    if (s.steady >= 0.6 && s.flatness < 0.001 && s.middle > 0.11) {
        if (s.note <= 50 && low >= 0.05 && s.center < 7.6) return answer(tonal, 95, bass, 70);
        if (s.note > 50 && low < 0.05) return answer(tonal, 95, instrument, 95);
        return answer(tonal, 95);
    }
    if (hit && s.peak_body > 6 && s.peak_body < 8.2 && s.center < 7.9 && s.center_high < 8.5 && s.middle > 0.03 && s.middle < 0.2 && s.flatness < 0.03 && s.range > 17) {
        if (s.center < 7.2 && s.flatness >= 0.0007) return answer(percussive, 85, tom, 85);
        return answer(percussive, 85);
    }
    if (hit && s.center > 10.2 && s.flatness > 0.01) {
        if (s.start[2] >= 0.1 && s.peak_start < 8.4) return answer(percussive, 95); // A body under the noise: a snare as often as a hat
        if (s.whole[5] >= 0.3 && s.whole[8] < 0.12 && s.center_high < 11.35 && s.middle < 0.045 && s.bursts >= 2) return answer(percussive, 95, clap, 90);
        if (s.fall30 <= 0.7 && s.flatness >= 0.19 && s.whole[8] >= 0.12) return answer(percussive, 95, hat, 85);
        if (s.fall30 >= 1.1 && s.change < 0.1) return answer(percussive, 95, cymbal, 80);
        return answer(percussive, 95);
    }
    if (hit && s.middle < 0.12 && s.flatness > 0.05 && s.peak_body > 6.8 && s.peak_body < 8.6) {
        if (s.start[2] >= 0.2 && s.change < 0.16) return answer(percussive, 95, snare, 95);
        return answer(percussive, 95);
    }
    if (s.middle >= 0.1 && s.fall30 >= 1.2 && s.clear <= 1 && s.tone < 0.87 && s.whole[7] + s.whole[8] >= 0.08 && s.rise <= 0.35) return answer(percussive, 95, cymbal, 90);
    if (hit && s.middle < 0.06) {
        if (s.tone > 0.985 && s.fall20 >= 0.15) return {}; // A marimba and a wood block differ too little.
        if (s.start[2] < 0.12 && s.tone > 0.73 && s.peak_start > 8.3) return answer(percussive, 95, percussion, 80);
        if (s.start[2] < 0.12 && s.tone < 0.73 && s.bursts >= 2) return answer(percussive, 95, clap, 90);
        return answer(percussive, 95);
    }
    if (s.flatness < 0.0008 && s.middle > 0.15 && s.range > 2.5 && s.notes < 9 && s.length >= 1.4) {
        if (s.center > 7.6 && low < 0.05) return answer(tonal, 95, instrument, 95);
        return answer(tonal, 95);
    }
    return {};
}

} // namespace

SoundSource classify(const SampleView& view, const SampleNotes& notes, std::span<const SampleCut> attacks, std::stop_token stop) {
    return decide(measure(view, notes, attacks, stop));
}

} // namespace kj::sample
