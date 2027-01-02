// #332 (ADR-153): phase analysis of multi-microphone recordings, stage 1: shared correlation, curves and placement.
#include "../test_devices.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/media_services.hpp>
#include <kj/phase.hpp>
#include <kj/sample_pair.hpp>
#include <kj/sample_phase.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace kj {
void signal_fft(std::vector<std::complex<double>>&);
}

using namespace kj;

namespace {

constexpr double pi = std::numbers::pi;

// The implementation of compare_samples before the correlation was shared, kept here to prove equal results bit for bit.
SamplePair reference_compare(const SampleView& a, const SampleView& b, double shift) {
    constexpr std::size_t most_windows = 240, fine = 4;
    check_sample_range(a.range, a.interleaved.size() / a.channels, a.rate);
    if (a.rate != b.rate) throw Error(ErrorCode::invalid, "The two recordings need the same sample rate");
    const auto size = std::bit_ceil(static_cast<std::size_t>(a.rate / 8));
    const auto window = [&] {
        std::vector<double> values(size);
        for (std::size_t i = 0; i < size; ++i)
            values[i] = 0.5 - 0.5 * std::cos(2 * pi * static_cast<double>(i) / static_cast<double>(size));
        return values;
    }();
    const auto offset = static_cast<std::int64_t>(std::llround(shift));
    const auto mono = [](const SampleView& view, std::int64_t frame) {
        const auto frames = static_cast<std::int64_t>(view.interleaved.size() / view.channels);
        if (frame < 0 || frame >= frames) return 0.0;
        double sum = 0;
        for (unsigned side = 0; side < view.channels; ++side)
            sum += view.interleaved[static_cast<std::size_t>(frame) * view.channels + side];
        return sum / view.channels;
    };
    const auto length = a.range.end - a.range.start;
    const auto count = std::clamp<std::uint64_t>(2 * length / size, 1, most_windows);
    std::vector<std::complex<double>> both(size), cross(size / 2);
    double energy_a = 0, energy_b = 0;
    for (std::uint64_t index = 0; index < count; ++index) {
        const auto first = static_cast<std::int64_t>(a.range.start + (length > size ? (length - size) * index / std::max<std::uint64_t>(1, count - 1) : 0));
        for (std::size_t i = 0; i < size; ++i) {
            const auto frame = first + static_cast<std::int64_t>(i);
            both[i] = {window[i] * mono(a, frame), window[i] * mono(b, frame + offset)};
        }
        signal_fft(both);
        for (std::size_t bin = 4; bin < size / 2; ++bin) {
            const auto up = both[bin], down = std::conj(both[size - bin]);
            const auto of_a = 0.5 * (up + down);
            const auto of_b = std::complex<double>(0, -0.5) * (up - down);
            cross[bin] += of_b * std::conj(of_a);
            energy_a += std::norm(of_a);
            energy_b += std::norm(of_b);
        }
    }
    SamplePair result{static_cast<double>(offset)};
    if (std::min(energy_a, energy_b) <= 1e-18 * std::max(energy_a, energy_b)) return result;
    std::vector<std::complex<double>> lags(size * fine);
    for (std::size_t bin = 0; bin < cross.size(); ++bin) lags[bin] = std::conj(cross[bin]);
    signal_fft(lags);
    const auto reach = static_cast<std::ptrdiff_t>(a.rate * sample_pair_reach_seconds * fine);
    double best = 0, highest = 0, lowest = 0;
    std::ptrdiff_t place = 0;
    for (auto lag = -reach; lag <= reach; ++lag) {
        const auto value = lags[static_cast<std::size_t>(lag < 0 ? lag + static_cast<std::ptrdiff_t>(lags.size()) : lag)].real();
        highest = std::max(highest, value);
        lowest = std::min(lowest, value);
        if (std::abs(value) > std::abs(best)) best = value, place = lag;
    }
    result.delay += static_cast<double>(place) / fine;
    result.inverted = best < 0;
    result.strength = std::min(1.0, std::abs(best) / std::sqrt(energy_a * energy_b));
    if (best != 0) result.clarity = 1 - (best < 0 ? highest : -lowest) / std::abs(best);
    return result;
}

std::vector<float> noise(std::size_t frames, unsigned seed, float amplitude = 1.0f) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> value(-amplitude, amplitude);
    std::vector<float> result(frames);
    for (auto& sample : result) sample = value(random);
    return result;
}

// A drum with a ringing body and a rattle, twice a second and never quite in time.
std::vector<float> drum(std::size_t frames, double rate, double tone, double rattle, unsigned seed) {
    std::vector<float> result(frames);
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> value(-1, 1), late(-600, 600);
    for (double at = 2000; at < static_cast<double>(frames); at += rate / 2.0 + late(random))
        for (std::size_t i = 0; i < static_cast<std::size_t>(rate / 4) && static_cast<std::size_t>(at) + i < frames; ++i) {
            const auto t = static_cast<double>(i) / rate;
            result[static_cast<std::size_t>(at) + i] += static_cast<float>(
                0.4 * std::sin(2 * pi * tone * t) * std::exp(-t / 0.06) + 0.4 * value(random) * std::exp(-t / rattle));
        }
    return result;
}

// `b[n] = a[n - delay]`, with linear interpolation for a fractional delay, zero outside the source.
std::vector<float> delayed(const std::vector<float>& source, double delay) {
    std::vector<float> result(source.size());
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto position = static_cast<double>(i) - delay;
        const auto base = static_cast<std::int64_t>(std::floor(position));
        const auto fraction = position - static_cast<double>(base);
        const auto at = [&](std::int64_t index) {
            return index >= 0 && static_cast<std::size_t>(index) < source.size() ? static_cast<double>(source[static_cast<std::size_t>(index)]) : 0.0;
        };
        result[i] = static_cast<float>((1 - fraction) * at(base) + fraction * at(base + 1));
    }
    return result;
}

std::vector<float> mixed(std::vector<float> first, const std::vector<float>& second, float gain = 1.0f) {
    for (std::size_t i = 0; i < first.size(); ++i) first[i] += gain * second[i];
    return first;
}

PlacedSignal placed_mono(const std::vector<float>& samples, bool inverted = false) {
    PlacedSignal signal;
    signal.inverted = inverted;
    signal.pieces.push_back({std::span<const float>(samples.data(), samples.size()), 1, 0, 0, samples.size()});
    return signal;
}

struct ProjectWork {
    Session session{Project{"Phase", 120'000, 1, {}}, test::devices(), application_media_services()};

    std::string edit(const std::string& lines) {
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        const auto result = session.commit(session.snapshot().revision, read_batch(input));
        return result.created.empty() ? std::string{} : std::to_string(result.created.front());
    }
    std::uint64_t admit(const std::string& name, unsigned rate, unsigned channels, const std::vector<float>& samples) {
        const std::array<Command, 1> command{AdmitAudioAsset{name, AssetMedia::create(rate, channels, samples)}};
        session.commit(session.snapshot().revision, command);
        return session.snapshot().project->assets.back().id.value;
    }
    const Project& project() const { return *session.snapshot().project; }
};

} // namespace

TEST_CASE("PHASE-001 the shared correlation keeps compare_samples bit for bit", "[unit]") {
    std::mt19937 random(90210);
    std::uniform_real_distribution<double> delay_distribution(-500, 500), shift_distribution(-20, 20);
    for (int round = 0; round < 16; ++round) {
        const unsigned rates[] = {8000u, 11025u, 44100u, 48000u};
        const auto rate = rates[round % 4];
        const auto channels = round % 3 == 0 ? 2u : 1u;
        const auto frames = static_cast<std::size_t>(rate) * (round % 2 ? 1 : 2) + 123;
        const auto source = noise(frames + 1000, 100 + static_cast<unsigned>(round));
        const auto other = delayed(source, delay_distribution(random));
        const auto extra_a = noise(frames * channels, 500 + static_cast<unsigned>(round));
        const auto extra_b = noise(frames * channels, 900 + static_cast<unsigned>(round));
        std::vector<float> a(frames * channels), b(frames * channels);
        for (std::size_t i = 0; i < frames; ++i) {
            for (unsigned c = 0; c < channels; ++c) {
                a[i * channels + c] = source[i] * (round % 7 == 0 ? -1.0f : 1.0f) + 0.05f * extra_a[i * channels + c];
                b[i * channels + c] = other[i] + 0.03f * extra_b[i * channels + c];
            }
        }
        const auto range_start = std::size_t{131};
        const auto range_end = frames - 17;
        const auto view_a = SampleView{a, rate, channels, {range_start, range_end}};
        const auto view_b = SampleView{b, rate, channels, {0, frames}};
        const auto chosen_shift = static_cast<double>(static_cast<int>(round % 5) * 3.25 - 6.5) +
                                  (round % 2 ? 0.0 : shift_distribution(random));
        const auto before = reference_compare(view_a, view_b, chosen_shift);
        const auto after = compare_samples(view_a, view_b, chosen_shift);
        CHECK(before.delay == after.delay);
        CHECK(before.inverted == after.inverted);
        CHECK(before.strength == after.strength);
        CHECK(before.clarity == after.clarity);
    }
}

TEST_CASE("PHASE-001 delays across the whole reach with fractional frames, bleed and noise", "[unit][audio]") {
    constexpr unsigned rate = 48'000;
    const auto source_frames = rate * 3;
    const auto snare = drum(source_frames, rate, 195, 0.05, 11);
    const auto kick = drum(source_frames, rate, 55, 0.004, 12);
    const auto noise_floor = noise(source_frames, 13, 1.0f);
    const auto first = mixed(snare, kick, 0.12f);
    const auto range = FrameRange{static_cast<std::uint64_t>(rate) / 2, static_cast<std::uint64_t>(rate) * 5 / 2};
    const std::array<double, 12> delays_ms{-30.0, -22.3, -15.0, -7.35, -1.0, -0.13, 0.0, 0.37, 2.5, 11.11, 20.0, 30.0};
    for (std::size_t index = 0; index < delays_ms.size(); ++index) {
        for (bool inverted : {false, true}) {
            if (index % 3 != 0 && inverted) continue;
            const auto frames = delays_ms[index] / 1000.0 * rate;
            auto second = delayed(snare, frames);
            if (inverted) for (auto& sample : second) sample = -sample;
            second = mixed(second, delayed(kick, 53), 0.1f);
            for (std::size_t i = 0; i < second.size(); ++i) second[i] += 0.015f * noise_floor[i];
            const auto a = placed_mono(first);
            const auto b = placed_mono(second);
            const std::array<FrameRange, 1> intervals{range};
            const auto summary = measure_phase_summary(a, b, rate, intervals);
            INFO("delay ms " << delays_ms[index] << " inverted " << inverted);
            CHECK(std::abs(summary.delay_frames - frames) <= 1.0);
            CHECK(summary.inverted == inverted);
            CHECK(summary.strength > 0.2);
        }
    }
}

TEST_CASE("PHASE-001 the curve follows the comb of a known delay and polarity", "[unit][audio]") {
    constexpr unsigned rate = 48'000;
    constexpr std::size_t window = 8192, frames = window * 8;
    constexpr std::int64_t delay = 1024;
    std::vector<float> source(frames, 0.0f);
    source[1000] = 1.0f;
    const auto signal_a = placed_mono(source);
    const std::array<FrameRange, 1> intervals{{0, frames}};
    for (bool opposite : {false, true}) {
        std::vector<float> shifted(frames);
        for (std::size_t i = 0; i < frames; ++i) {
            const auto from = (static_cast<std::int64_t>(i) - delay) % static_cast<std::int64_t>(frames);
            shifted[i] = source[static_cast<std::size_t>((from + static_cast<std::int64_t>(frames)) % static_cast<std::int64_t>(frames))];
            if (opposite) shifted[i] = -shifted[i];
        }
        const auto signal_b = placed_mono(shifted);
        const auto summary = measure_phase_summary(signal_a, signal_b, rate, intervals);
        INFO("opposite " << opposite);
        CHECK(summary.clear);
        CHECK(std::abs(summary.delay_frames - static_cast<double>(delay)) < 0.25);
        CHECK(summary.inverted == opposite);
        CHECK(summary.heard_inverted == opposite);
        const auto curve = measure_phase_curve(signal_a, signal_b, rate, intervals, summary);
        CHECK(curve.windows >= 4);
        CHECK(curve.windows <= frames / window);
        REQUIRE(curve.coherence_available);
        const auto resolution = static_cast<double>(rate) / static_cast<double>(window);
        const auto sign = opposite ? -1.0 : 1.0;
        std::size_t assessable = 0;
        for (const auto& band : curve.bands) {
            if (!band.assessable) continue;
            ++assessable;
            double weight_sum = 0, ratio_sum = 0, minimum = 0;
            bool has_min = false;
            for (std::size_t bin = 4; bin < window / 2; ++bin) {
                const auto frequency = (static_cast<double>(bin) - 0.5) * resolution;
                const auto top = frequency + resolution;
                if (top <= band.low || frequency >= band.high) continue;
                const auto weight = std::max(0.0, std::min(top, band.high) - std::max(frequency, band.low)) / resolution;
                if (weight <= 0) continue;
                const auto phase = 2 * pi * static_cast<double>(bin) * static_cast<double>(delay) / static_cast<double>(window);
                const auto ratio = 1.0 + sign * std::cos(phase);
                const auto db = std::max(-120.0, 10.0 * std::log10(std::max(ratio, 1e-12)));
                weight_sum += weight;
                ratio_sum += weight * ratio;
                if (!has_min || db < minimum) minimum = db, has_min = true;
            }
            const auto expected = 10.0 * std::log10(std::max(ratio_sum / weight_sum, 1e-12));
            CHECK(band.now_db == Catch::Approx(expected).margin(0.05));
            CHECK(band.corrected_db == Catch::Approx(10.0 * std::log10(2.0)).margin(0.05));
            CHECK(band.corrected_min_db == Catch::Approx(10.0 * std::log10(2.0)).margin(0.05));
            if (has_min) CHECK(band.now_min_db == Catch::Approx(std::max(-120.0, minimum)).margin(0.05));
        }
        CHECK(assessable >= 20);
        bool saw_narrow = false;
        for (const auto& band : curve.bands)
            if (band.assessable && band.now_min_db < band.now_db - 10.0) saw_narrow = true;
        CHECK(saw_narrow); // A band keeps its narrow notch, not only its mean.
        // The spectrum of the real sum over the whole range matches the predicted band levels.
        std::vector<std::complex<double>> sum_spectrum(frames), a_spectrum(frames), b_spectrum(frames);
        for (std::size_t i = 0; i < frames; ++i) {
            sum_spectrum[i] = {source[i] + shifted[i], 0.0};
            a_spectrum[i] = {source[i], 0.0};
            b_spectrum[i] = {shifted[i], 0.0};
        }
        signal_fft(sum_spectrum);
        signal_fft(a_spectrum);
        signal_fft(b_spectrum);
        const auto whole_resolution = static_cast<double>(rate) / static_cast<double>(frames);
        for (const auto& band : curve.bands) {
            if (!band.assessable) continue;
            double sum_power = 0, reference_power = 0;
            for (std::size_t bin = 0; bin < frames / 2; ++bin) {
                const auto frequency = static_cast<double>(bin) * whole_resolution;
                if (frequency < band.low || frequency >= band.high) continue;
                sum_power += std::norm(sum_spectrum[bin]);
                reference_power += std::norm(a_spectrum[bin]) + std::norm(b_spectrum[bin]);
            }
            REQUIRE(reference_power > 0);
            const auto real_db = std::max(-120.0, 10.0 * std::log10(std::max(sum_power / reference_power, 1e-12)));
            CHECK(band.now_db == Catch::Approx(real_db).margin(0.5));
        }
    }
}

TEST_CASE("PHASE-001 a set of signals is transformed once and pairs share the spectra", "[unit]") {
    constexpr unsigned rate = 48'000;
    const auto frames = std::size_t{rate} * 2;
    const auto base = drum(frames, rate, 195, 0.05, 51);
    auto delayed_base = delayed(base, 13.25);
    for (auto& sample : delayed_base) sample = -sample;
    const auto unrelated = drum(frames, rate, 55, 0.05, 52);
    const auto signal_a = placed_mono(base);
    const auto signal_b = placed_mono(delayed_base);
    const auto signal_c = placed_mono(unrelated);
    const std::array<PlacedSignal, 3> signals{signal_a, signal_b, signal_c};
    const std::vector<FrameRange> interval{{0, frames}};
    const std::array<PhasePairPlan, 2> plans{{{0, 1, std::vector<FrameRange>{FrameRange{0, frames}}},
                                              {0, 2, std::vector<FrameRange>{FrameRange{0, frames}}}}};
    const auto shared = measure_phase_summaries(signals, rate, plans);
    REQUIRE(shared.size() == 2);
    const auto direct_b = measure_phase_summary(signal_a, signal_b, rate, interval);
    const auto direct_c = measure_phase_summary(signal_a, signal_c, rate, interval);
    CHECK(std::abs(shared[0].delay_frames - direct_b.delay_frames) < 1e-6);
    CHECK(shared[0].inverted == direct_b.inverted);
    CHECK(shared[0].strength == Catch::Approx(direct_b.strength).margin(1e-9));
    CHECK(shared[0].clear == direct_b.clear);
    CHECK(shared[0].windows == direct_b.windows);
    CHECK(std::abs(shared[1].delay_frames - direct_c.delay_frames) < 1e-6);
    CHECK(shared[1].strength == Catch::Approx(direct_c.strength).margin(1e-9));
    CHECK_FALSE(shared[1].clear);
}

TEST_CASE("PHASE-001 unrelated sounds, silence, a tone and a ringing drum are not confident", "[unit][audio]") {
    constexpr unsigned rate = 48'000;
    const auto frames = static_cast<std::size_t>(rate) * 2;
    const std::array<FrameRange, 1> intervals{{0, frames}};
    const auto check = [&](const std::vector<float>& a, const std::vector<float>& b, const char* name) {
        INFO(name);
        const auto first = placed_mono(a);
        const auto second = placed_mono(b);
        const auto summary = measure_phase_summary(first, second, rate, intervals);
        CHECK_FALSE(summary.clear);
        return summary;
    };
    const auto first_drum = drum(frames, rate, 195, 0.05, 1);
    const auto second_drum = drum(frames, rate, 55, 0.05, 2);
    check(first_drum, second_drum, "unrelated drums");
    const auto silence = std::vector<float>(frames, 0.0f);
    CHECK(check(silence, silence, "silence").strength == 0);
    CHECK(check(first_drum, silence, "one silent").strength == 0);
    std::vector<float> tone(frames), other_tone(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        tone[i] = static_cast<float>(0.5 * std::sin(2 * pi * 1000.0 * static_cast<double>(i) / rate));
        other_tone[i] = static_cast<float>(0.5 * std::sin(2 * pi * 700.0 * static_cast<double>(i) / rate));
    }
    check(tone, delayed(tone, 37.0), "tone delayed");
    auto inverted_tone = delayed(tone, 23.0);
    for (auto& sample : inverted_tone) sample = -sample;
    check(tone, inverted_tone, "tone inverted");
    check(tone, other_tone, "tone other");
    const auto ring = drum(frames, rate, 195, 0.0005, 3);
    auto inverted_ring = delayed(ring, 15.0);
    for (auto& sample : inverted_ring) sample = -sample;
    check(ring, inverted_ring, "ringing drum");
    // Unrelated noise has low coherence everywhere, so no band is shown as a problem.
    const auto long_frames = std::size_t{8192} * 32;
    const auto noise_a = noise(long_frames, 31);
    const auto noise_b = noise(long_frames, 32);
    const auto a_signal = placed_mono(noise_a);
    const auto b_signal = placed_mono(noise_b);
    const std::array<FrameRange, 1> long_intervals{{0, long_frames}};
    const auto unrelated = measure_phase_summary(a_signal, b_signal, rate, long_intervals);
    CHECK_FALSE(unrelated.clear);
    const auto unrelated_curve = measure_phase_curve(a_signal, b_signal, rate, long_intervals, unrelated);
    REQUIRE(unrelated_curve.coherence_available);
    for (std::size_t i = 0; i < unrelated_curve.bands.size(); ++i) {
        INFO("unrelated band " << i << " coherence " << unrelated_curve.bands[i].coherence << " db "
                               << unrelated_curve.bands[i].now_db);
        CHECK_FALSE(unrelated_curve.bands[i].assessable);
    }
    const auto empty_samples = std::vector<float>(long_frames, 0.0f);
    const auto empty_signal = placed_mono(empty_samples);
    const auto empty_summary = measure_phase_summary(a_signal, empty_signal, rate, long_intervals);
    const auto empty_curve = measure_phase_curve(a_signal, empty_signal, rate, long_intervals, empty_summary);
    INFO("empty curve windows " << empty_curve.windows << " coherence available " << empty_curve.coherence_available);
    for (std::size_t i = 0; i < empty_curve.bands.size(); ++i) {
        INFO("empty band " << i << " coherence " << empty_curve.bands[i].coherence << " db " << empty_curve.bands[i].now_db);
        CHECK_FALSE(empty_curve.bands[i].assessable);
    }
}

TEST_CASE("PHASE-001 analysis matches relations.measure and reads polarity through parents", "[contract]") {
    constexpr unsigned rate = 48'000;
    ProjectWork work;
    const auto snare = drum(rate * 6, rate, 195, 0.05, 7);
    const auto asset_a = work.admit("Top", rate, 1, snare);
    // The second recording begins the same sound 250 ms earlier in its file, placed 250 ms later in the project.
    const auto shift_frames = 12'000;
    const auto advanced = std::vector<float>(snare.begin() + shift_frames, snare.end());
    const auto asset_b = work.admit("Bottom", rate, 1, advanced);
    const auto top = work.edit("tracks.add \"Top\"");
    const auto bottom = work.edit("tracks.add \"Bottom\"");
    work.edit("audio-regions.add " + top + " " + std::to_string(asset_a) + " 0 0 " + std::to_string(snare.size()));
    work.edit("audio-regions.add " + bottom + " " + std::to_string(asset_b) + " 480 0 " + std::to_string(advanced.size()));
    const auto relation = work.edit("relations.add \"same-source\" " + top + ' ' + bottom + " \"proposed\" \"agent\" \"\"");
    work.edit("relations.measure " + relation);
    const auto measured = work.project().relations.front().measured;
    REQUIRE(measured);
    CHECK(measured->delay_us == -250'000);
    CHECK_FALSE(measured->inverted);
    REQUIRE(measured->clear());

    PhaseRequest request;
    request.tracks = {TrackId{std::stoull(top)}, TrackId{std::stoull(bottom)}};
    request.reference = request.tracks.front();
    request.range = {Tick{0}, Tick{11520}};
    request.revision = work.session.snapshot().revision;
    const auto result = analyze_phase(work.project(), request);
    CHECK(result.algorithm_version == sample_phase_version);
    CHECK(result.revision == request.revision);
    CHECK(result.levels == "recorded");
    CHECK(result.channels == "mono-sum");
    REQUIRE(result.pairs.size() == 1);
    REQUIRE(result.pairs[0].measurements.size() == 1);
    const auto& measurement = result.pairs[0].measurements.front();
    CHECK(measurement.recorded_delay_us == measured->delay_us);
    CHECK(measurement.recorded_delay_frames == Catch::Approx(-static_cast<double>(shift_frames)).margin(0.001));
    CHECK(measurement.heard_delay_frames == Catch::Approx(0.0).margin(1.0));
    CHECK(measurement.inverted == measured->inverted);
    CHECK_FALSE(measurement.heard_inverted);
    CHECK(measurement.clear == measured->clear());
    CHECK(measurement.windows >= 2);
    REQUIRE(measurement.covered.size() == 1);
    CHECK(measurement.covered.front().start == Tick{480});
    CHECK(measurement.covered.front().end == Tick{11520});

    // A polarity switch on a parent turns the child too, while the recording itself stays un-inverted.
    const auto kit = work.edit("tracks.add \"Kit\"");
    work.edit("tracks.set-parent " + bottom + ' ' + kit);
    work.edit("tracks.set-polarity " + kit + " 1");
    const auto turned = analyze_phase(work.project(), request);
    REQUIRE(turned.tracks.size() == 2);
    CHECK(turned.tracks[1].inverted);
    CHECK(turned.pairs[0].measurements.front().inverted == measured->inverted);
    CHECK(turned.pairs[0].measurements.front().heard_inverted);
    // Gains do not change the recorded levels the analysis reads.
    work.edit("audio-regions.set-properties " + std::to_string(work.project().tracks[0].regions[0].id.value) + " 600 0 0 0");
    work.edit("tracks.set-gain " + top + " -1200");
    const auto gained = analyze_phase(work.project(), request);
    CHECK(gained.pairs[0].measurements.front().recorded_delay_us == measured->delay_us);
    CHECK(gained.pairs[0].measurements.front().strength == turned.pairs[0].measurements.front().strength);
}

TEST_CASE("PHASE-001 punched takes stay separate and gaps carry their reasons", "[contract]") {
    constexpr unsigned rate = 48'000;
    ProjectWork work;
    const auto take_one = drum(rate * 2, rate, 195, 0.05, 21);
    const auto take_two = drum(rate * 2, rate, 160, 0.05, 22);
    const auto asset_a1 = work.admit("A1", rate, 1, take_one);
    const auto asset_a2 = work.admit("A2", rate, 1, take_two);
    auto b1 = delayed(take_one, 7.0);
    auto b2 = delayed(take_two, -11.0);
    for (auto& sample : b2) sample = -sample;
    const auto asset_b1 = work.admit("B1", rate, 1, b1);
    const auto asset_b2 = work.admit("B2", rate, 1, b2);
    const auto a = work.edit("tracks.add \"A\"");
    const auto b = work.edit("tracks.add \"B\"");
    // 120 BPM at 48 kHz: one tick is 25 frames.
    work.edit("audio-regions.add " + a + " " + std::to_string(asset_a1) + " 0 0 96000");
    work.edit("audio-regions.add " + a + " " + std::to_string(asset_a2) + " 3840 0 96000");
    work.edit("audio-regions.add " + a + " " + std::to_string(asset_a1) + " 7680 0 48000");
    work.edit("audio-regions.add " + b + " " + std::to_string(asset_b1) + " 0 0 96000");
    work.edit("audio-regions.add " + b + " " + std::to_string(asset_b2) + " 3840 0 96000");
    const auto muted = work.edit("audio-regions.add " + b + " " + std::to_string(asset_b1) + " 9600 0 48000");
    work.edit("audio-regions.set-properties " + muted + " 0 1 0 0");
    const auto stretched = work.edit("audio-regions.add " + b + " " + std::to_string(asset_b2) + " 11520 0 48000");
    work.edit("audio-regions.set-time-pitch " + stretched + " 1500000 0");

    PhaseRequest request;
    request.tracks = {TrackId{std::stoull(a)}, TrackId{std::stoull(b)}};
    request.range = {Tick{0}, Tick{14400}};
    const auto result = analyze_phase(work.project(), request);
    REQUIRE(result.pairs.size() == 1);
    const auto& pair = result.pairs[0];
    REQUIRE(pair.measurements.size() == 2);
    const auto first = std::ranges::find_if(pair.measurements, [&](const PhaseMeasurement& m) { return m.from == AudioAssetId{asset_a1}; });
    const auto second = std::ranges::find_if(pair.measurements, [&](const PhaseMeasurement& m) { return m.from == AudioAssetId{asset_a2}; });
    REQUIRE(first != pair.measurements.end());
    REQUIRE(second != pair.measurements.end());
    CHECK(std::abs(first->recorded_delay_frames - 7.0) <= 1.0);
    CHECK_FALSE(first->inverted);
    CHECK(std::abs(second->recorded_delay_frames + 11.0) <= 1.0);
    CHECK(second->inverted);
    REQUIRE(first->covered.size() == 1);
    CHECK(first->covered.front().start == Tick{0});
    CHECK(first->covered.front().end == Tick{3840});
    REQUIRE(second->covered.size() == 1);
    CHECK(second->covered.front().start == Tick{3840});
    CHECK(second->covered.front().end == Tick{7680});
    const auto has_omission = [&](const std::vector<PhaseOmission>& list, PhaseReason reason, Tick start, Tick end) {
        return std::ranges::any_of(list, [&](const PhaseOmission& item) {
            return item.reason == reason && item.start == start && item.end == end;
        });
    };
    INFO("pair omissions " << pair.omitted.size());
    CHECK(has_omission(pair.omitted, PhaseReason::single_sided, Tick{7680}, Tick{9600}));
    CHECK(has_omission(pair.omitted, PhaseReason::muted, Tick{9600}, Tick{11520}));
    CHECK(has_omission(pair.omitted, PhaseReason::stretched, Tick{11520}, Tick{14400}));
    const auto& track_b = result.tracks[1];
    CHECK(has_omission(track_b.omitted, PhaseReason::muted, Tick{9600}, Tick{11520}));
    CHECK(has_omission(track_b.omitted, PhaseReason::stretched, Tick{11520}, Tick{14400}));
    // Requesting the curve adds it without changing the values.
    request.curves = {{request.tracks[0], request.tracks[1]}};
    const auto curved = analyze_phase(work.project(), request);
    for (std::size_t i = 0; i < curved.pairs[0].measurements.size(); ++i) {
        const auto& item = curved.pairs[0].measurements[i];
        CHECK(item.curve_requested);
        CHECK(item.curve.bands.size() == 31);
        CHECK(item.curve.windows > 0);
    }
}

TEST_CASE("PHASE-002 the phase job runs off the message thread, reports progress and cancels", "[contract]") {
    constexpr unsigned rate = 48'000;
    ProjectWork work;
    const auto mono = drum(rate * 3, rate, 195, 0.05, 71);
    auto opposite = delayed(mono, 12.0);
    for (auto& sample : opposite) sample = -sample;
    const auto first_asset = work.admit("A", rate, 1, mono);
    const auto second_asset = work.admit("B", rate, 1, opposite);
    const auto a = work.edit("tracks.add \"A\"");
    const auto b = work.edit("tracks.add \"B\"");
    work.edit("audio-regions.add " + a + " " + std::to_string(first_asset) + " 0 0 " + std::to_string(mono.size()));
    work.edit("audio-regions.add " + b + " " + std::to_string(second_asset) + " 0 0 " + std::to_string(mono.size()));
    PhaseRequest request;
    request.tracks = {TrackId{std::stoull(a)}, TrackId{std::stoull(b)}};
    request.reference = request.tracks.front();
    request.range = {Tick{0}, Tick{5760}};
    request.curves = {{request.tracks[0], request.tracks[1]}};
    request.revision = work.session.snapshot().revision;
    const auto before = work.session.snapshot();
    AudioJobs jobs(test::devices());
    const auto admitted = jobs.submit_phase("owner", "phase-one", work.session.snapshot().project, request);
    CHECK(admitted.phase_job);
    CHECK(admitted.phase_revision == request.revision);
    AudioJobInfo done;
    for (int i = 0; i < 3000; ++i) {
        done = jobs.status("owner", "phase-one", AudioJobKind::analysis);
        if (done.state != AudioJobState::queued && done.state != AudioJobState::running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(done.state == AudioJobState::completed);
    REQUIRE(done.phase);
    CHECK(done.progress_permille == 1000);
    const auto direct = analyze_phase(*before.project, request);
    std::ostringstream first_text, second_text;
    write_phase_result(first_text, *done.phase);
    write_phase_result(second_text, direct);
    CHECK(first_text.str() == second_text.str());
    const auto text = first_text.str();
    CHECK(text.find("\"algorithm\":{\"name\":\"track-phase\",\"version\":2}") != std::string::npos);
    CHECK(text.find("\"levels\":\"recorded\"") != std::string::npos);
    CHECK(text.find("\"channels\":\"mono-sum\"") != std::string::npos);
    CHECK(text.find("\"order\":") != std::string::npos);
    CHECK(text.find("\"curveRequested\":true") != std::string::npos);
    CHECK(text.find("\"status\":\"needs-correction\"") != std::string::npos);
    // Other owners cannot see this result; running and cancelling leave the project unchanged.
    CHECK_THROWS_AS(jobs.status("other", "phase-one", AudioJobKind::analysis), Error);
    CHECK(work.session.snapshot().revision == before.revision);
    CHECK(work.session.snapshot().project == before.project);

    const auto cancelled = jobs.submit_phase("owner", "phase-two", work.session.snapshot().project, request);
    jobs.cancel("owner", cancelled.id, AudioJobKind::analysis);
    const auto state = jobs.status("owner", cancelled.id, AudioJobKind::analysis);
    CHECK(state.state == AudioJobState::cancelled);
    CHECK(work.session.snapshot().project == before.project);
}

TEST_CASE("PHASE-002 the summary is ordered worst first and higher levels are clear", "[unit][audio]") {
    constexpr unsigned rate = 48'000;
    const auto frames = std::size_t{rate} * 2;
    const auto source = drum(frames, rate, 195, 0.05, 81);
    auto good = delayed(source, 1.0);
    // An inverted copy with no delay loses nearly all the shared sound; a one-frame delay keeps almost all of it.
    auto bad = source;
    for (auto& sample : bad) sample = -sample;
    const auto unrelated = drum(frames, rate, 55, 0.05, 82);
    const auto clean = std::array<PlacedSignal, 4>{placed_mono(source), placed_mono(good), placed_mono(bad),
                                                   placed_mono(unrelated)};
    const auto plan = [&](std::size_t first, std::size_t second) {
        return PhasePairPlan{first, second, {FrameRange{0, frames}}};
    };
    const std::array<PhasePairPlan, 3> plans{plan(0, 1), plan(0, 2), plan(0, 3)};
    const auto summaries = measure_phase_summaries(clean, rate, plans);
    REQUIRE(summaries.size() == 3);
    CHECK(summaries[0].clear);
    CHECK(summaries[1].clear);
    CHECK(summaries[1].inverted);
    CHECK_FALSE(summaries[2].clear);

    // Build a project with the same three pairs and check the ordering and status in the JSON result.
    ProjectWork work;
    const auto a = work.admit("A", rate, 1, source);
    const auto b = work.admit("B", rate, 1, good);
    const auto c = work.admit("C", rate, 1, bad);
    const auto d = work.admit("D", rate, 1, unrelated);
    const auto ta = work.edit("tracks.add \"A\"");
    const auto tb = work.edit("tracks.add \"B\"");
    const auto tc = work.edit("tracks.add \"C\"");
    const auto td = work.edit("tracks.add \"D\"");
    for (const auto& [track, asset] : std::array<std::pair<std::string, std::uint64_t>, 4>{{{ta, a}, {tb, b}, {tc, c}, {td, d}}})
        work.edit("audio-regions.add " + track + " " + std::to_string(asset) + " 0 0 " + std::to_string(frames));
    PhaseRequest request;
    request.tracks = {TrackId{std::stoull(ta)}, TrackId{std::stoull(tb)}, TrackId{std::stoull(tc)}, TrackId{std::stoull(td)}};
    request.range = {Tick{0}, Tick{3840}};
    const auto result = analyze_phase(work.project(), request);
    std::ostringstream text;
    write_phase_result(text, result);
    const auto json = text.str();
    const auto bad_position = json.find("\"from\":\"" + ta + "\",\"to\":\"" + tc + "\"");
    const auto good_position = json.find("\"from\":\"" + ta + "\",\"to\":\"" + tb + "\"");
    const auto unrelated_position = json.find("\"from\":\"" + ta + "\",\"to\":\"" + td + "\"");
    REQUIRE(bad_position != std::string::npos);
    REQUIRE(good_position != std::string::npos);
    REQUIRE(unrelated_position != std::string::npos);
    CHECK(bad_position < good_position);
    CHECK(good_position < unrelated_position);
}

TEST_CASE("PHASE-002 stale results follow edits of the analyzed tracks only", "[unit]") {
    constexpr unsigned rate = 48'000;
    ProjectWork work;
    const auto mono = drum(rate, rate, 195, 0.05, 91);
    const auto first_asset = work.admit("A", rate, 1, mono);
    const auto second_asset = work.admit("B", rate, 1, mono);
    const auto a = work.edit("tracks.add \"A\"");
    const auto b = work.edit("tracks.add \"B\"");
    const auto c = work.edit("tracks.add \"C\"");
    (void) c;
    work.edit("audio-regions.add " + a + " " + std::to_string(first_asset) + " 0 0 " + std::to_string(mono.size()));
    work.edit("audio-regions.add " + b + " " + std::to_string(second_asset) + " 0 0 " + std::to_string(mono.size()));
    PhaseRequest request;
    request.tracks = {TrackId{std::stoull(a)}, TrackId{std::stoull(b)}};
    request.range = {Tick{0}, Tick{1920}};
    const auto snapshot = std::make_shared<const Project>(work.project());
    const auto result = analyze_phase(*snapshot, request);
    CHECK_FALSE(phase_result_stale(*snapshot, *snapshot, result));
    const auto solo_edit = work.edit("tracks.set-solo " + a + " 1");
    (void) solo_edit;
    CHECK_FALSE(phase_result_stale(work.project(), *snapshot, result));
    work.edit("tracks.set-gain " + a + " -300");
    CHECK(phase_result_stale(work.project(), *snapshot, result));
    const auto after_gain = std::make_shared<const Project>(work.project());
    const auto again = analyze_phase(*after_gain, request);
    CHECK_FALSE(phase_result_stale(*after_gain, *after_gain, again));
    work.edit("tracks.set-gain " + c + " -300");
    CHECK_FALSE(phase_result_stale(work.project(), *after_gain, again));
    work.edit("tracks.set-polarity " + b + " 1");
    CHECK(phase_result_stale(work.project(), *after_gain, again));
}

TEST_CASE("PHASE-001 stereo cancellation, mixed sample rates, overlaps and the time limit are reported", "[contract]") {
    constexpr unsigned rate = 48'000;
    ProjectWork work;
    const auto mono = drum(rate * 2, rate, 195, 0.05, 41);
    const auto mono_asset = work.admit("Mono", rate, 1, mono);
    std::vector<float> stereo(mono.size() * 2);
    for (std::size_t i = 0; i < mono.size(); ++i) {
        stereo[i * 2] = mono[i];
        stereo[i * 2 + 1] = -mono[i];
    }
    const auto stereo_asset = work.admit("StereoCancel", rate, 2, stereo);
    const auto a = work.edit("tracks.add \"Mono\"");
    const auto b = work.edit("tracks.add \"Stereo\"");
    work.edit("audio-regions.add " + a + " " + std::to_string(mono_asset) + " 0 0 " + std::to_string(mono.size()));
    work.edit("audio-regions.add " + b + " " + std::to_string(stereo_asset) + " 0 0 " + std::to_string(mono.size()));
    PhaseRequest request;
    request.tracks = {TrackId{std::stoull(a)}, TrackId{std::stoull(b)}};
    request.range = {Tick{0}, Tick{3840}};
    request.curves = {{request.tracks[0], request.tracks[1]}};
    const auto result = analyze_phase(work.project(), request);
    REQUIRE(result.pairs.size() == 1);
    REQUIRE(result.pairs[0].measurements.size() == 1);
    const auto& measurement = result.pairs[0].measurements.front();
    CHECK(result.tracks[1].stereo);
    CHECK(result.tracks[1].stereo_cancels);
    CHECK(measurement.stereo_cancels);
    CHECK_FALSE(measurement.clear);
    REQUIRE(measurement.curve.bands.size() == 31);
    for (const auto& band : measurement.curve.bands) CHECK_FALSE(band.assessable);

    // Different sample rates are refused with a reason.
    ProjectWork rates;
    const auto short_a = drum(rate, rate, 195, 0.05, 42);
    const auto short_b = drum(44'100, 44'100, 195, 0.05, 43);
    const auto rate_a = rates.admit("48k", rate, 1, short_a);
    const auto rate_b = rates.admit("44k", 44'100, 1, short_b);
    const auto ra = rates.edit("tracks.add \"48k\"");
    const auto rb = rates.edit("tracks.add \"44k\"");
    rates.edit("audio-regions.add " + ra + " " + std::to_string(rate_a) + " 0 0 " + std::to_string(short_a.size()));
    rates.edit("audio-regions.add " + rb + " " + std::to_string(rate_b) + " 0 0 " + std::to_string(short_b.size()));
    PhaseRequest different;
    different.tracks = {TrackId{std::stoull(ra)}, TrackId{std::stoull(rb)}};
    different.range = {Tick{0}, Tick{960}};
    const auto refused = analyze_phase(rates.project(), different);
    REQUIRE(refused.pairs.size() == 1);
    CHECK(refused.pairs[0].measurements.empty());
    REQUIRE_FALSE(refused.pairs[0].omitted.empty());
    CHECK(refused.pairs[0].omitted.front().reason == PhaseReason::sample_rate);
    CHECK(refused.pairs[0].omitted.front().start == Tick{0});
    CHECK(refused.pairs[0].omitted.front().end == Tick{960});

    // Overlapping items on one track cannot be attributed to one recording.
    ProjectWork overlaps;
    const auto oa = overlaps.admit("O", rate, 1, short_a);
    const auto other_sound = drum(rate, rate, 160, 0.05, 44);
    const auto ob = overlaps.admit("P", rate, 1, other_sound);
    const auto ot1 = overlaps.edit("tracks.add \"One\"");
    const auto ot2 = overlaps.edit("tracks.add \"Two\"");
    overlaps.edit("audio-regions.add " + ot1 + " " + std::to_string(oa) + " 0 0 24000");
    overlaps.edit("audio-regions.add " + ot1 + " " + std::to_string(oa) + " 0 0 24000");
    overlaps.edit("audio-regions.add " + ot2 + " " + std::to_string(ob) + " 0 0 24000");
    PhaseRequest overlapping;
    overlapping.tracks = {TrackId{std::stoull(ot1)}, TrackId{std::stoull(ot2)}};
    overlapping.range = {Tick{0}, Tick{960}};
    const auto overlap_result = analyze_phase(overlaps.project(), overlapping);
    CHECK(overlap_result.pairs[0].measurements.empty());
    const auto overlap_reason = std::ranges::find_if(overlap_result.pairs[0].omitted, [](const PhaseOmission& item) {
        return item.reason == PhaseReason::overlapping;
    });
    CHECK(overlap_reason != overlap_result.pairs[0].omitted.end());
    CHECK(std::ranges::any_of(overlap_result.tracks[0].omitted, [](const PhaseOmission& item) {
        return item.reason == PhaseReason::overlapping;
    }));

    // A range longer than ten minutes is cut visibly, with its reason.
    PhaseRequest long_request;
    long_request.tracks = request.tracks;
    long_request.range = {Tick{0}, Tick{2'400'000}};
    const auto limited = analyze_phase(work.project(), long_request);
    CHECK(limited.limited);
    CHECK(limited.max_seconds == sample_analysis_max_seconds);
    CHECK(limited.analysed_range.end < limited.range.end);
    REQUIRE_FALSE(limited.omitted.empty());
    CHECK(limited.omitted.front().reason == PhaseReason::time_limit);
    CHECK(limited.omitted.front().start == limited.analysed_range.end);
    CHECK(limited.omitted.front().end == limited.range.end);
}
