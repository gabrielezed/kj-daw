#include <kj/sample_notes.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <ostream>

namespace kj {
namespace {

// Pitch candidates come from YIN (de Cheveigné and Kawahara, 2002) every 10 ms. A Viterbi path picks one
// candidate or "no pitch" per frame, and a second path turns the pitch curve into notes, so vibrato and glides do
// not break a note into pieces. Costs below are on the scale of the normalized difference: 0 periodic, 1 noise.
constexpr double hop_seconds = 0.010, window_seconds = 0.030;
constexpr std::size_t max_candidates = 8;
constexpr double clear_percent = 50;     // Below this share of pitched sound, notes would be guesses.
constexpr double unpitched_cost = 0.22;  // A frame less periodic than this is better explained as unpitched.
constexpr double octave_cost = 0.02;     // Per octave below the highest pitch: every multiple of a period repeats too.
constexpr double overlap_cost = 0.10;    // A pitch without energy of its own needs to be much clearer than the others.
constexpr double jump_cost = 0.35;       // Per octave between neighboring frames.
constexpr double voicing_cost = 0.14;    // Entering or leaving a pitched part.
constexpr double silence_floor = -60, silence_below_peak = -50; // dBFS, and dB relative to the loudest frame.
constexpr double note_change_cost = 6;   // Against a squared distance from the note in units of `note_spread`.
constexpr double note_spread = 0.5, note_far = 8;
constexpr std::size_t shortest_note = 6, attack_span = 4, longest_attack = 5; // In 10 ms frames.
constexpr double attack_rise = 6, attack_dip = 3; // dB: a rise over `attack_span` frames after a dip repeats a note.

double decibels(double power) { return power > 0 ? 10 * std::log10(power) : -200.0; }
double semitones(double hz) { return 69 + 12 * std::log2(hz / 440.0); }

struct Signal {
    std::vector<float> samples;
    double rate;
    std::ptrdiff_t size() const { return static_cast<std::ptrdiff_t>(samples.size()); }
    float at(std::ptrdiff_t index) const {
        return index < 0 || index >= size() ? 0.0f : samples[static_cast<std::size_t>(index)];
    }
};

// Sums to mono, removes the mean and divides rates of 40 kHz and more by a whole factor, to at least 20 kHz.
Signal prepare(std::span<const float> input, unsigned rate, unsigned channels, FrameRange range, std::stop_token stop) {
    const auto frames = static_cast<std::ptrdiff_t>(range.end - range.start);
    std::vector<float> mono(static_cast<std::size_t>(frames));
    double mean = 0;
    for (std::size_t i = 0; i < mono.size(); ++i) {
        if (i % 65536 == 0) check_audio_stop(stop);
        float sum = 0;
        for (unsigned c = 0; c < channels; ++c) sum += input[(static_cast<std::size_t>(range.start) + i) * channels + c];
        mono[i] = sum / static_cast<float>(channels);
        mean += mono[i];
    }
    mean /= static_cast<double>(frames);
    for (auto& sample : mono) sample -= static_cast<float>(mean);
    const auto factor = static_cast<std::ptrdiff_t>(std::max(1u, rate / 20'000));
    if (factor == 1) return {std::move(mono), static_cast<double>(rate)};
    const auto half = 8 * factor;
    std::vector<float> taps(static_cast<std::size_t>(2 * half + 1));
    double gain = 0;
    for (std::ptrdiff_t i = -half; i <= half; ++i) {
        const auto x = std::numbers::pi * 0.9 * static_cast<double>(i) / static_cast<double>(factor);
        const auto tap = (i == 0 ? 1 : std::sin(x) / x) *
                         (0.5 + 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / static_cast<double>(half + 1)));
        taps[static_cast<std::size_t>(i + half)] = static_cast<float>(tap);
        gain += tap;
    }
    Signal result{std::vector<float>(static_cast<std::size_t>((frames + factor - 1) / factor)),
                  static_cast<double>(rate) / static_cast<double>(factor)};
    for (std::ptrdiff_t out = 0; out < result.size(); ++out) {
        if (out % 16384 == 0) check_audio_stop(stop);
        const auto center = out * factor;
        float sum = 0;
        for (auto i = std::max(-half, -center); i <= std::min(half, frames - 1 - center); ++i)
            sum += taps[static_cast<std::size_t>(i + half)] * mono[static_cast<std::size_t>(center + i)];
        result.samples[static_cast<std::size_t>(out)] = sum / static_cast<float>(gain);
    }
    return result;
}

struct Candidate {
    double hz, difference;
    bool overlapping{};
    double cost() const {
        return difference + octave_cost * std::log2(sample_notes_highest_hz / hz) + (overlapping ? overlap_cost : 0);
    }
};

struct Frame {
    double level{-200}; // dBFS
    std::array<Candidate, max_candidates> candidates{};
    std::size_t count{};
    double hz{}, difference{1}; // The chosen pitch, 0 when there is none.
    bool overlapping{};
};

double squared_distance(const float* a, const float* b, std::size_t count) {
    std::array<float, 8> lanes{}; // Separate sums let the compiler use vector instructions.
    std::size_t i = 0;
    for (; i + lanes.size() <= count; i += lanes.size())
        for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
            const auto delta = a[i + lane] - b[i + lane];
            lanes[lane] += delta * delta;
        }
    double sum = 0;
    for (; i < count; ++i) sum += static_cast<double>(a[i] - b[i]) * (a[i] - b[i]);
    for (const auto lane : lanes) sum += lane;
    return sum;
}

class PitchReader {
public:
    explicit PitchReader(const Signal& signal)
        : signal_(signal), window_(static_cast<std::size_t>(signal.rate * window_seconds)),
          shortest_(std::max<std::size_t>(2, static_cast<std::size_t>(signal.rate / sample_notes_highest_hz))),
          longest_(static_cast<std::size_t>(std::ceil(signal.rate / sample_notes_lowest_hz)) + 1),
          local_(window_ + 2 * longest_ + 4), difference_(longest_ + 1) {}

    double level(std::ptrdiff_t center) const {
        const auto half = static_cast<std::ptrdiff_t>(window_ / 2);
        double sum = 0, weight = 0;
        for (auto i = -half; i <= half; ++i) {
            const auto w = 0.5 + 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / static_cast<double>(half + 1));
            const double x = signal_.at(center + i);
            sum += w * x * x;
            weight += w;
        }
        return decibels(sum / weight);
    }

    void candidates(std::ptrdiff_t center, Frame& frame) {
        // Both compared windows sit symmetrically around the frame, so long periods do not shift it in time.
        const auto reach = static_cast<std::ptrdiff_t>((window_ + longest_) / 2 + 1);
        for (std::size_t i = 0; i < local_.size(); ++i) local_[i] = signal_.at(center - reach + static_cast<std::ptrdiff_t>(i));
        double running = 0;
        difference_[0] = 1;
        for (std::size_t lag = 1; lag <= longest_; ++lag) {
            const auto first = local_.data() + static_cast<std::size_t>(reach) - (window_ + lag) / 2;
            const auto sum = squared_distance(first, first + lag, window_);
            running += sum;
            difference_[lag] = running > 0 ? sum * static_cast<double>(lag) / running : 1;
        }
        frame.count = 0;
        for (auto lag = shortest_; lag < longest_; ++lag) {
            const auto a = difference_[lag - 1], b = difference_[lag], c = difference_[lag + 1];
            if (b >= 0.5 || b > a || b >= c) continue;
            const auto curve = a - 2 * b + c;
            const auto offset = curve > 0 ? 0.5 * (a - c) / curve : 0.0;
            const Candidate found{signal_.rate / (static_cast<double>(lag) + offset), std::max(0.0, b - 0.25 * (a - c) * offset)};
            if (frame.count < max_candidates) {
                frame.candidates[frame.count++] = found;
                continue;
            }
            const auto worst = std::ranges::max_element(frame.candidates, {}, &Candidate::cost);
            if (found.cost() < worst->cost()) *worst = found;
        }
        for (std::size_t c = 0; c < frame.count; ++c) {
            auto& candidate = frame.candidates[c];
            // One that already costs more than "no pitch" is not worth checking.
            candidate.overlapping = candidate.cost() < unpitched_cost + voicing_cost && overlapping(center, candidate.hz);
        }
    }

    // A chord repeats at a period far below its notes. Its apparent pitch then has no energy of its own and gaps
    // among its next harmonics, while one voice with a missing fundamental still has a full series above it. A pitch
    // whose first harmonics hold almost none of the sound is refused too.
    bool overlapping(std::ptrdiff_t center, double hz) const {
        const auto half = static_cast<std::ptrdiff_t>(signal_.rate * std::min(0.05, 3 / hz));
        std::array<double, 7> power{};
        double weights = 0, squares = 0, energy = 0;
        for (auto i = -half; i <= half; ++i) {
            const auto w = 0.5 + 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / static_cast<double>(half + 1));
            const auto sample = w * signal_.at(center + i);
            weights += w;
            squares += w * w;
            energy += sample * sample;
        }
        energy /= squares;
        for (std::size_t h = 0; h < power.size(); ++h) {
            const auto frequency = hz * static_cast<double>(h + 1);
            if (frequency > signal_.rate * 0.4) break;
            const auto turn = 2 * std::numbers::pi * frequency / signal_.rate;
            const double cosine = std::cos(turn), sine = std::sin(turn);
            double x = std::cos(turn * static_cast<double>(-half)), y = std::sin(turn * static_cast<double>(-half));
            double re = 0, im = 0;
            for (auto i = -half; i <= half; ++i) {
                const auto w = 0.5 + 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / static_cast<double>(half + 1));
                const auto sample = w * signal_.at(center + i);
                re += sample * x;
                im += sample * y;
                const auto next = x * cosine - y * sine;
                y = x * sine + y * cosine;
                x = next;
            }
            power[h] = 2 * (re * re + im * im) / (weights * weights);
        }
        if (std::accumulate(power.begin(), power.end(), 0.0) < energy * 0.05) return true;
        const auto strongest = *std::ranges::max_element(power);
        if (power[0] > strongest * 0.01) return false; // -20 dB
        return std::ranges::count_if(power.begin() + 1, power.end(), [&](double p) { return p < strongest * 0.0025; }) >= 2;
    }

private:
    const Signal& signal_;
    std::size_t window_, shortest_, longest_;
    std::vector<float> local_;
    std::vector<double> difference_;
};

// The cheapest path through the candidates, with "no pitch" as the last choice of every frame.
void choose_pitch(std::vector<Frame>& frames) {
    constexpr auto none = max_candidates;
    using Costs = std::array<double, max_candidates + 1>;
    std::vector<std::array<std::uint8_t, max_candidates + 1>> from(frames.size());
    Costs costs{};
    for (std::size_t f = 0; f < frames.size(); ++f) {
        Costs next;
        next.fill(std::numeric_limits<double>::infinity());
        const auto step = [&](std::size_t state, double own, auto&& transition) {
            for (std::size_t before = 0; before <= none; ++before) {
                if (f == 0 ? before != none : before != none && before >= frames[f - 1].count) continue;
                const auto cost = costs[before] + own + (f == 0 ? 0 : transition(before));
                if (cost < next[state]) next[state] = cost, from[f][state] = static_cast<std::uint8_t>(before);
            }
        };
        for (std::size_t c = 0; c < frames[f].count; ++c) {
            const auto hz = frames[f].candidates[c].hz;
            step(c, frames[f].candidates[c].cost(), [&](std::size_t before) {
                return before == none ? voicing_cost
                                      : jump_cost * std::abs(std::log2(hz / frames[f - 1].candidates[before].hz));
            });
        }
        step(none, unpitched_cost, [&](std::size_t before) { return before == none ? 0.0 : voicing_cost; });
        costs = next;
    }
    auto state = static_cast<std::size_t>(std::ranges::min_element(costs) - costs.begin());
    for (auto f = frames.size(); f-- > 0;) {
        if (state != none) {
            frames[f].hz = frames[f].candidates[state].hz;
            frames[f].difference = frames[f].candidates[state].difference;
            frames[f].overlapping = frames[f].candidates[state].overlapping;
        }
        state = from[f][state];
    }
}

struct Part {
    SampleSegmentKind kind;
    std::size_t first, last; // Half-open, in analysis frames.
    std::size_t attack{};    // Leading frames of a note without a pitch of their own.
};

// Splits one pitched run into semitones around the common tuning. Changing note costs more than a vibrato saves.
void split_notes(const std::vector<Frame>& frames, std::size_t first, std::size_t last, double tuning, std::vector<Part>& out) {
    constexpr int lowest = 26;
    constexpr std::size_t notes = 74;
    using Costs = std::array<double, notes>;
    std::vector<std::array<std::uint8_t, notes>> from(last - first);
    Costs costs{};
    for (auto f = first; f < last; ++f) {
        const auto best = static_cast<std::size_t>(std::ranges::min_element(costs) - costs.begin());
        const auto change = costs[best] + note_change_cost;
        const auto pitch = semitones(frames[f].hz) - tuning;
        for (std::size_t n = 0; n < notes; ++n) {
            const auto stay = costs[n] <= change;
            from[f - first][n] = static_cast<std::uint8_t>(stay ? n : best);
            const auto distance = (pitch - lowest - static_cast<double>(n)) / note_spread;
            costs[n] = (stay ? costs[n] : change) + std::min(note_far, 0.5 * distance * distance);
        }
    }
    auto note = static_cast<std::size_t>(std::ranges::min_element(costs) - costs.begin());
    std::vector<std::size_t> cuts{last};
    for (auto f = last; f-- > first;) {
        const auto before = from[f - first][note];
        if (f > first && before != note) cuts.push_back(f);
        note = before;
    }
    cuts.push_back(first);
    std::ranges::reverse(cuts);
    for (std::size_t i = 0; i + 1 < cuts.size(); ++i) {
        // The same key struck again: the level jumps while the pitch stays.
        auto begin = cuts[i];
        for (auto f = begin + shortest_note; f + shortest_note <= cuts[i + 1]; ++f) {
            const auto rise = [&](std::size_t at) { return frames[at + attack_span / 2].level - frames[at - attack_span / 2].level; };
            auto before = -200.0;
            for (auto g = begin; g < f; ++g) before = std::max(before, frames[g].level);
            if (before < frames[f - attack_span / 2].level + attack_dip) continue; // Still the first attack.
            if (rise(f) < attack_rise || rise(f) < rise(f - 1) || rise(f) < rise(f + 1)) continue;
            out.push_back({SampleSegmentKind::note, begin, f});
            begin = f;
            f += shortest_note - 1;
        }
        out.push_back({SampleSegmentKind::note, begin, cuts[i + 1]});
    }
}

// The offset shared by the pitched frames, as a circular mean over one semitone.
double common_tuning(const std::vector<Frame>& frames) {
    double x = 0, y = 0;
    for (const auto& frame : frames) {
        if (frame.hz <= 0) continue;
        const auto angle = 2 * std::numbers::pi * semitones(frame.hz);
        x += std::cos(angle);
        y += std::sin(angle);
    }
    return x == 0 && y == 0 ? 0 : std::atan2(y, x) / (2 * std::numbers::pi);
}

SampleSegment describe(const std::vector<Frame>& frames, const Part& part) {
    SampleSegment result{part.kind, {}};
    if (part.kind != SampleSegmentKind::note) return result;
    std::vector<double> pitches;
    double clarity = 0;
    for (auto f = part.first + part.attack; f < part.last; ++f) {
        pitches.push_back(frames[f].hz);
        clarity += 1 - frames[f].difference;
    }
    const auto middle = pitches.begin() + static_cast<std::ptrdiff_t>(pitches.size() / 2);
    std::ranges::nth_element(pitches, middle);
    const auto exact = semitones(*middle);
    result.note = static_cast<int>(std::lround(exact));
    result.cents = (exact - result.note) * 100;
    result.frequency = *middle;
    result.confidence = std::clamp(100 * clarity / static_cast<double>(pitches.size()), 0.0, 100.0);
    return result;
}

} // namespace

std::shared_ptr<const AudioAssetContent> available_asset(const Project& project, AudioAssetId id) {
    const auto* asset = find_asset(project, id);
    if (!asset) throw Error(ErrorCode::missing, "Unknown audio asset");
    if (!asset->content) throw Error(ErrorCode::missing, "The audio of this asset is unavailable; restore it first");
    return asset->content;
}

void check_sample_range(FrameRange range, std::uint64_t frames, unsigned rate) {
    if (range.start >= range.end || range.end > frames)
        throw Error(ErrorCode::invalid, "Choose a non-empty frame range inside the sample's " + std::to_string(frames) + " frames");
    if (range.end - range.start > std::uint64_t{rate} * sample_notes_max_seconds)
        throw Error(ErrorCode::limit, "Select at most " + std::to_string(sample_notes_max_seconds) + " seconds of the sample");
}

SampleNotes detect_sample_notes(std::span<const float> input, unsigned rate, unsigned channels, FrameRange range,
                                std::stop_token stop) {
    if (rate == 0 || channels == 0 || input.size() % channels != 0)
        throw Error(ErrorCode::invalid, "Invalid sample layout");
    check_sample_range(range, input.size() / channels, rate);
    const auto signal = prepare(input, rate, channels, range, stop);
    PitchReader reader(signal);
    const auto hop = signal.rate * hop_seconds;
    const auto center = [&](std::size_t f) { return static_cast<std::ptrdiff_t>((static_cast<double>(f) + 0.5) * hop); };
    std::vector<Frame> frames(std::max<std::size_t>(1, static_cast<std::size_t>(static_cast<double>(signal.size()) / hop)));
    auto loudest = -200.0;
    for (std::size_t f = 0; f < frames.size(); ++f) {
        if (f % 64 == 0) check_audio_stop(stop);
        frames[f].level = reader.level(center(f));
        loudest = std::max(loudest, frames[f].level);
    }
    const auto floor = std::max(silence_floor, loudest + silence_below_peak);
    for (std::size_t f = 0; f < frames.size(); ++f) {
        if (f % 16 == 0) check_audio_stop(stop);
        if (frames[f].level >= floor) reader.candidates(center(f), frames[f]);
    }
    choose_pitch(frames);
    std::size_t sounding = 0, pitched = 0;
    for (auto& frame : frames) {
        if (frame.overlapping) frame.hz = 0;
        sounding += frame.level >= floor;
        pitched += frame.hz > 0;
    }
    SampleNotes result{range, rate, SampleTexture::silent, 0, 0, {}, 0};
    if (sounding) {
        result.pitched = 100.0 * static_cast<double>(pitched) / static_cast<double>(sounding);
        result.texture = result.pitched >= clear_percent ? SampleTexture::single : SampleTexture::unclear;
        if (result.texture == SampleTexture::unclear) return result;
    }
    const auto tuning = common_tuning(frames);
    std::vector<Part> parts;
    for (std::size_t f = 0; f < frames.size();) {
        const auto kind_of = [&](const Frame& frame) {
            return frame.level < floor ? SampleSegmentKind::silent
                 : frame.hz > 0        ? SampleSegmentKind::note
                                       : SampleSegmentKind::unpitched;
        };
        const auto kind = kind_of(frames[f]);
        auto last = f + 1;
        while (last < frames.size() && kind_of(frames[last]) == kind) ++last;
        if (kind == SampleSegmentKind::note) split_notes(frames, f, last, tuning, parts);
        else parts.push_back({kind, f, last});
        f = last;
    }
    // Too short to be heard as a note, so it belongs to the unpitched sound around it.
    std::vector<Part> merged;
    for (auto part : parts) {
        if (part.kind == SampleSegmentKind::note && part.last - part.first < shortest_note) part.kind = SampleSegmentKind::unpitched;
        if (!merged.empty() && part.kind != SampleSegmentKind::note && merged.back().kind == part.kind) merged.back().last = part.last;
        else merged.push_back(part);
    }
    // A short unpitched sound right before a note is its attack: a consonant, a pick or a hammer.
    for (std::size_t i = 1; i < merged.size(); ++i) {
        auto& attack = merged[i - 1];
        if (merged[i].kind != SampleSegmentKind::note || attack.kind != SampleSegmentKind::unpitched ||
            attack.last - attack.first > longest_attack) continue;
        merged[i].attack = merged[i].first - attack.first;
        merged[i].first = attack.first;
        attack.last = attack.first;
    }
    std::erase_if(merged, [](const Part& part) { return part.first == part.last; });
    result.total = merged.size();
    if (merged.size() > sample_notes_max_segments) merged.resize(sample_notes_max_segments);
    for (const auto& part : merged) {
        const auto edge = [&](std::size_t f) {
            return f == frames.size() ? range.end
                                      : range.start + static_cast<std::uint64_t>(static_cast<double>(f) * hop_seconds * rate);
        };
        auto segment = describe(frames, part);
        segment.frames = {edge(part.first), edge(part.last)};
        result.segments.push_back(segment);
    }
    result.tuning = 100 * tuning;
    return result;
}

void write_sample_notes(std::ostream& out, const SampleNotes& result) {
    constexpr std::array textures{"single", "unclear", "silent"};
    constexpr std::array kinds{"note", "unpitched", "silent"};
    const auto rounded = [](double value, double scale) { return std::round(value * scale) / scale; };
    out << "{\"algorithm\":\"" << sample_notes_algorithm << "\",\"version\":" << sample_notes_version
        << ",\"startFrame\":" << result.frames.start << ",\"endFrame\":" << result.frames.end
        << ",\"sampleRateHz\":" << result.rate << ",\"texture\":\"" << textures[static_cast<std::size_t>(result.texture)]
        << "\",\"pitchedPercent\":" << rounded(result.pitched, 10) << ",\"tuningCents\":" << rounded(result.tuning, 10)
        << ",\"total\":" << result.total << ",\"truncated\":" << (result.total > result.segments.size() ? "true" : "false")
        << ",\"segments\":[";
    for (std::size_t i = 0; i < result.segments.size(); ++i) {
        const auto& segment = result.segments[i];
        out << (i ? "," : "") << "{\"kind\":\"" << kinds[static_cast<std::size_t>(segment.kind)]
            << "\",\"startFrame\":" << segment.frames.start << ",\"endFrame\":" << segment.frames.end;
        if (segment.kind == SampleSegmentKind::note)
            out << ",\"note\":" << segment.note << ",\"cents\":" << rounded(segment.cents, 10)
                << ",\"frequencyHz\":" << rounded(segment.frequency, 100)
                << ",\"confidence\":" << rounded(segment.confidence, 10);
        out << '}';
    }
    out << "]}";
}

} // namespace kj
