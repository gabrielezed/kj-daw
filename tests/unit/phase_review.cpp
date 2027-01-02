// #332 (ADR-153): measured loss ordering, fractional-delay curve accuracy and shared multi-interval summaries.
#include "../test_devices.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/phase.hpp>
#include <kj/session.hpp>
#include <kj/sample_pair.hpp>
#include <kj/sample_phase.hpp>
#include <kj/spectrum.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace kj {
void signal_fft(std::vector<std::complex<double>>&);
}

using namespace kj;

namespace {

constexpr double pi = std::numbers::pi;
constexpr unsigned review_rate = 48'000;

std::vector<float> noise(std::size_t frames, unsigned seed, float amplitude = 1.0f) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> value(-amplitude, amplitude);
    std::vector<float> result(frames);
    for (auto& sample : result) sample = value(random);
    return result;
}

std::vector<float> drum(std::size_t frames, double tone, double rattle, unsigned seed) {
    std::vector<float> result(frames);
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> value(-1, 1), late(-600, 600);
    for (double at = 2000; at < static_cast<double>(frames); at += review_rate / 2.0 + late(random))
        for (std::size_t i = 0; i < static_cast<std::size_t>(review_rate / 4) && static_cast<std::size_t>(at) + i < frames; ++i) {
            const auto t = static_cast<double>(i) / review_rate;
            result[static_cast<std::size_t>(at) + i] += static_cast<float>(
                0.4 * std::sin(2 * pi * tone * t) * std::exp(-t / 0.06) + 0.35 * value(random) * std::exp(-t / rattle));
        }
    return result;
}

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

PlacedSignal placed_mono(const std::vector<float>& samples) {
    PlacedSignal signal;
    signal.pieces.push_back({std::span<const float>(samples.data(), samples.size()), 1, 0, 0, samples.size()});
    return signal;
}

std::vector<std::pair<double, double>> band_edges(unsigned rate) {
    constexpr double edge = 1.1220184543019633;
    std::vector<std::pair<double, double>> result;
    for (std::size_t i = 0; i < third_octave_count; ++i) {
        const auto center = 1000.0 * std::pow(10.0, (static_cast<double>(i) - 17.0) / 10.0);
        const auto low = center / edge;
        const auto high = std::min(center * edge, static_cast<double>(rate) / 2.0);
        result.emplace_back(low, std::max(low, high));
    }
    return result;
}

std::vector<double> band_power(const std::vector<float>& samples, unsigned rate) {
    std::vector<std::complex<double>> spectrum(samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) spectrum[i] = {samples[i], 0.0};
    signal_fft(spectrum);
    const auto edges = band_edges(rate);
    std::vector<double> power(edges.size(), 0.0);
    const auto df = static_cast<double>(rate) / static_cast<double>(samples.size());
    for (std::size_t bin = 0; bin < samples.size() / 2; ++bin) {
        const auto frequency = (static_cast<double>(bin) + 0.5) * df;
        for (std::size_t band = 0; band < edges.size(); ++band)
            if (frequency >= edges[band].first && frequency < edges[band].second) {
                power[band] += std::norm(spectrum[bin]);
                break;
            }
    }
    return power;
}

struct ProjectWork {
    Session session{Project{"Phase review", 120'000, 1, {}}, test::devices()};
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

TEST_CASE("PHASE-003 measured loss ranks real cancellations and leaves a quiet room microphone clear", "[unit][audio]") {
    const auto frames = std::size_t{review_rate} * 2;
    const auto source = drum(frames, 55, 0.03, 81);
    const auto short_copy = delayed(source, 2.0);
    const auto long_copy = delayed(source, 300.0);
    auto opposite = source;
    for (auto& sample : opposite) sample = -sample;
    const auto room_noise = noise(frames, 82, 0.05f);
    auto room = delayed(source, 300.0);
    for (std::size_t i = 0; i < frames; ++i) room[i] = 0.12f * room[i] + room_noise[i];
    auto quiet_copy = delayed(source, 10.0);
    const auto floor = noise(frames, 83, 0.02f);
    for (std::size_t i = 0; i < frames; ++i) quiet_copy[i] = 0.25f * quiet_copy[i] + floor[i];
    const std::array<FrameRange, 1> intervals{{0, frames}};
    const auto measure = [&](const std::vector<float>& right) {
        return measure_phase_summary(placed_mono(source), placed_mono(right), review_rate, intervals);
    };
    const auto short_summary = measure(short_copy);
    const auto long_summary = measure(long_copy);
    const auto opposite_summary = measure(opposite);
    const auto room_summary = measure(room);
    const auto quiet_summary = measure(quiet_copy);
    for (const auto* summary : {&short_summary, &long_summary, &opposite_summary, &room_summary, &quiet_summary}) {
        REQUIRE(summary->clear);
        REQUIRE(summary->has_sum);
        REQUIRE(summary->bands.size() == 31);
        CHECK(std::ranges::any_of(summary->bands, [](const PhaseBandLevel& band) { return band.assessable; }));
    }
    INFO("short " << short_summary.sum_db << " long " << long_summary.sum_db << " opposite " << opposite_summary.sum_db
                  << " room " << room_summary.sum_db << " quiet " << quiet_summary.sum_db);
    CHECK(opposite_summary.sum_db < long_summary.sum_db);
    CHECK(long_summary.sum_db < short_summary.sum_db);
    CHECK(long_summary.sum_db < room_summary.sum_db);
    CHECK(long_summary.sum_db < quiet_summary.sum_db);
    CHECK(room_summary.sum_db > -1.0);
    CHECK(quiet_summary.sum_db > -1.0);

    // The project result exposes the same measured band levels, sorted worst first, with the room microphone clear.
    ProjectWork work;
    const auto a = work.admit("Top", review_rate, 1, source);
    const auto b = work.admit("Short", review_rate, 1, short_copy);
    const auto c = work.admit("Long", review_rate, 1, long_copy);
    const auto d = work.admit("Room", review_rate, 1, room);
    const auto ta = work.edit("tracks.add \"Top\"");
    const auto tb = work.edit("tracks.add \"Short\"");
    const auto tc = work.edit("tracks.add \"Long\"");
    const auto td = work.edit("tracks.add \"Room\"");
    for (const auto& [track, asset] : std::array<std::pair<std::string, std::uint64_t>, 4>{{{ta, a}, {tb, b}, {tc, c}, {td, d}}})
        work.edit("audio-regions.add " + track + " " + std::to_string(asset) + " 0 0 " + std::to_string(frames));
    PhaseRequest request;
    request.tracks = {TrackId{std::stoull(ta)}, TrackId{std::stoull(tb)}, TrackId{std::stoull(tc)}, TrackId{std::stoull(td)}};
    request.range = {Tick{0}, Tick{3840}};
    const auto result = analyze_phase(work.project(), request);
    const auto pair_of = [&](TrackId from, TrackId to) -> const PhasePairResult& {
        return *std::ranges::find_if(result.pairs, [&](const PhasePairResult& pair) {
            return (pair.from == from && pair.to == to) || (pair.from == to && pair.to == from);
        });
    };
    const auto& short_pair = pair_of(TrackId{std::stoull(ta)}, TrackId{std::stoull(tb)});
    const auto& long_pair = pair_of(TrackId{std::stoull(ta)}, TrackId{std::stoull(tc)});
    const auto& room_pair = pair_of(TrackId{std::stoull(ta)}, TrackId{std::stoull(td)});
    REQUIRE(phase_pair_worst_level_db(long_pair));
    REQUIRE(phase_pair_worst_level_db(short_pair));
    CHECK(*phase_pair_worst_level_db(long_pair) < *phase_pair_worst_level_db(short_pair));
    CHECK(phase_pair_needs_correction(long_pair));
    CHECK_FALSE(phase_pair_needs_correction(room_pair));
    const auto& measurement = room_pair.measurements.front();
    REQUIRE(measurement.bands.size() == 31);
    CHECK(measurement.has_level);
    CHECK(std::ranges::any_of(measurement.bands, [](const PhaseBandLevel& band) { return band.assessable; }));
    std::ostringstream json;
    write_phase_result(json, result);
    const auto text = json.str();
    CHECK(text.find("\"sumDb\":") != std::string::npos);
    CHECK(text.find("\"bands\":[") != std::string::npos);
    CHECK(text.find("energy-weighted mean sum level") != std::string::npos);
    const auto longPos = text.find("\"from\":\"" + ta + "\",\"to\":\"" + tc + "\"");
    const auto shortPos = text.find("\"from\":\"" + ta + "\",\"to\":\"" + tb + "\"");
    REQUIRE(longPos != std::string::npos);
    REQUIRE(shortPos != std::string::npos);
    CHECK(longPos < shortPos);
}

TEST_CASE("PHASE-004 fractional-delay curves match the comb formula and the real sum per band", "[unit][audio]") {
    const std::size_t frames = 8192 * 16;
    const auto source = noise(frames, 77, 0.25f);
    const std::array<FrameRange, 1> intervals{{0, frames}};
    const auto edges = band_edges(review_rate);
    for (const double delay : {3.37, 12.75}) {
        for (const float gain : {1.0f, 0.4f}) {
            auto second = delayed(source, delay);
            for (auto& sample : second) sample *= gain;
            const auto floor = noise(frames, 78, 0.015f);
            for (std::size_t i = 0; i < frames; ++i) second[i] += floor[i];
            const auto first_signal = placed_mono(source);
            const auto second_signal = placed_mono(second);
            const auto summary = measure_phase_summary(first_signal, second_signal, review_rate, intervals);
            REQUIRE(summary.clear);
            const auto curve = measure_phase_curve(first_signal, second_signal, review_rate, intervals, summary);
            REQUIRE(curve.coherence_available);
            const auto sum = mixed(source, second);
            const auto power_a = band_power(source, review_rate);
            const auto power_b = band_power(second, review_rate);
            const auto power_sum = band_power(sum, review_rate);
            // The theoretical comb for an ideal fractional delay at the measured delay, weighted by the actual band powers.
            std::vector<double> theoretical(frames / 2, 0.0);
            std::vector<std::complex<double>> spec_a(frames), spec_b(frames);
            for (std::size_t i = 0; i < frames; ++i) {
                spec_a[i] = {source[i], 0.0};
                spec_b[i] = {second[i], 0.0};
            }
            signal_fft(spec_a);
            signal_fft(spec_b);
            double theoretical_sum_now = 0, actual_sum_now = 0, theoretical_sum_den = 0;
            std::size_t checked = 0;
            double worst_real_error = 0;
            for (std::size_t band = 0; band < edges.size(); ++band) {
                const auto& measured = curve.bands[band];
                if (!measured.assessable) continue;
                const auto ratio = power_sum[band] / std::max(power_a[band] + power_b[band], 1e-30);
                const auto real_db = std::max(-120.0, 10.0 * std::log10(std::max(ratio, 1e-12)));
                const auto error = std::abs(measured.now_db - real_db);
                worst_real_error = std::max(worst_real_error, error);
                CHECK(error <= 2.0);
                // Theoretical comb using the measured delay and gain, integrated over the bins in the band.
                double num = 0, den = 0;
                const auto df = static_cast<double>(review_rate) / static_cast<double>(frames);
                for (std::size_t bin = 1; bin < frames / 2; ++bin) {
                    const auto frequency = (static_cast<double>(bin) + 0.5) * df;
                    if (frequency < edges[band].first || frequency >= edges[band].second) continue;
                    const auto phase = 2 * pi * frequency * summary.delay_frames / review_rate;
                    const auto pa = std::norm(spec_a[bin]), pb = std::norm(spec_b[bin]);
                    const auto comb = (pa + pb + 2.0 * std::sqrt(pa * pb) * std::cos(phase)) / std::max(pa + pb, 1e-30);
                    num += std::max(0.0, comb) * (pa + pb);
                    den += pa + pb;
                }
                if (den <= 0) continue;
                const auto comb_db = std::max(-120.0, 10.0 * std::log10(std::max(num / den, 1e-12)));
                CHECK(measured.now_db == Catch::Approx(comb_db).margin(2.0));
                ++checked;
                theoretical_sum_now += num;
                theoretical_sum_den += den;
                actual_sum_now += power_sum[band];
            }
            INFO("delay " << delay << " gain " << gain << " checked " << checked << " worst real error " << worst_real_error
                          << " predicted total " << (theoretical_sum_den > 0 ? 10.0 * std::log10(std::max(theoretical_sum_now / theoretical_sum_den, 1e-12)) : -120.0));
            CHECK(checked >= 20);
            CHECK(worst_real_error <= 2.0);
        }
    }
}

TEST_CASE("PHASE-005 shared summaries cover every interval, match direct analysis and report progress", "[unit][audio]") {
    const auto frames = std::size_t{review_rate} * 3;
    const auto source = drum(frames, 195, 0.05, 61);
    auto second = delayed(source, 13.25);
    for (auto& sample : second) sample = -sample;
    const auto third = drum(frames, 55, 0.05, 62);
    const auto signals = std::array{placed_mono(source), placed_mono(second), placed_mono(third)};
    const std::vector<FrameRange> intervals{{1000, 30'000}, {70'000, 110'000}, {120'000, 140'000}};
    const std::array<PhasePairPlan, 2> plans{{{0, 1, intervals}, {0, 2, intervals}}};
    std::vector<double> progress;
    const auto shared = measure_phase_summaries(signals, review_rate, plans, {}, [&](double value) { progress.push_back(value); });
    REQUIRE(shared.size() == 2);
    REQUIRE_FALSE(progress.empty());
    CHECK(std::ranges::is_sorted(progress));
    CHECK(progress.back() == 1.0);
    CHECK(progress.front() >= 0.0);
    CHECK(progress.size() >= 3);
    const auto direct = measure_phase_summary(signals[0], signals[1], review_rate, intervals);
    CHECK(std::abs(shared[0].delay_frames - direct.delay_frames) < 1e-3);
    CHECK(shared[0].inverted == direct.inverted);
    CHECK(shared[0].clear == direct.clear);
    CHECK(shared[0].windows == direct.windows);
    CHECK(shared[0].sum_db == Catch::Approx(direct.sum_db).margin(0.05));
    REQUIRE(shared[0].bands.size() == direct.bands.size());
    for (std::size_t i = 0; i < shared[0].bands.size(); ++i) {
        CHECK(shared[0].bands[i].assessable == direct.bands[i].assessable);
        if (shared[0].bands[i].assessable)
            CHECK(shared[0].bands[i].now_db == Catch::Approx(direct.bands[i].now_db).margin(0.05));
    }
    CHECK_FALSE(shared[1].clear);
}
