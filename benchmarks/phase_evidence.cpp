// MIX-013 (#332): reproducible evidence for realistic phase material, 24-track cost and cancellation latency.
#include <kj/asset_media.hpp>
#include <kj/frame_range.hpp>
#include <kj/phase.hpp>
#include <kj/project.hpp>
#include <kj/sample_analysis.hpp>
#include <kj/sample_phase.hpp>
#include <kj/spectrum.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <random>
#include <span>
#include <sstream>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace kj {
void signal_fft(std::vector<std::complex<double>>&);
}

namespace {

using namespace kj;

constexpr double pi = std::numbers::pi;

struct Memory {
    double workingMb{}, peakMb{}, privateMb{};
};

Memory memory_now() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        constexpr double mb = 1024.0 * 1024.0;
        return {static_cast<double>(counters.WorkingSetSize) / mb, static_cast<double>(counters.PeakWorkingSetSize) / mb,
                static_cast<double>(counters.PrivateUsage) / mb};
    }
    return {};
#else
    std::ifstream status("/proc/self/status");
    std::string line;
    double peak = 0, rss = 0;
    while (std::getline(status, line)) {
        if (line.rfind("VmHWM:", 0) == 0) peak = std::stod(line.substr(6)) / 1024.0;
        if (line.rfind("VmRSS:", 0) == 0) rss = std::stod(line.substr(6)) / 1024.0;
    }
    return {rss, peak, rss};
#endif
}

std::vector<float> hit_wave(unsigned rate, double tone, double sweep, double tone_decay, double noise, double noise_decay,
                            std::size_t length, unsigned seed, double highPass = 0.0) {
    std::vector<float> samples(length);
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> uniform(-1.0, 1.0);
    double phase = 0, filtered = 0;
    for (std::size_t i = 0; i < length; ++i) {
        const auto t = static_cast<double>(i) / static_cast<double>(rate);
        const auto frequency = tone + sweep * std::exp(-t / 0.025);
        phase += 2.0 * pi * frequency / static_cast<double>(rate);
        auto noise_sample = uniform(random);
        if (highPass > 0) {
            filtered = highPass * (filtered + noise_sample - (i ? uniform(random) : 0.0));
            noise_sample = filtered;
        }
        samples[i] = static_cast<float>(0.55 * std::sin(phase) * std::exp(-t / tone_decay) +
                                        0.4 * noise * noise_sample * std::exp(-t / noise_decay));
    }
    return samples;
}

struct KitPattern {
    unsigned rate{};
    std::size_t frames{};
    std::array<std::vector<float>, 4> hits; // kick, snare, hats, tom
    std::array<std::array<std::size_t, 16>, 4> steps{}; // 16th steps in a 2 s bar
};

void add_at(std::vector<float>& target, const std::vector<float>& hit, std::int64_t first, float gain) {
    for (std::size_t i = 0; i < hit.size(); ++i) {
        const auto place = first + static_cast<std::int64_t>(i);
        if (place < 0 || static_cast<std::size_t>(place) >= target.size()) continue;
        target[static_cast<std::size_t>(place)] += gain * hit[i];
    }
}

// Generates 24 realistic tracks from one shared performance: direct close mics, bleed, stereo-like overheads with
// reflections and room microphones with longer reflections and higher noise floors.
Project kit_project(unsigned rate, std::size_t frames, int tracks, bool inverted_room = false) {
    const auto hit_length = static_cast<std::size_t>(rate * 0.42);
    KitPattern kit;
    kit.rate = rate;
    kit.frames = frames;
    kit.hits[0] = hit_wave(rate, 62, 150, 0.038, 2.0, 0.034, hit_length, 11);
    kit.hits[1] = hit_wave(rate, 185, 60, 0.035, 1.8, 0.06, hit_length, 12);
    kit.hits[2] = hit_wave(rate, 4200, 0, 0.012, 1.2, 0.018, hit_length, 13, 0.35);
    kit.hits[3] = hit_wave(rate, 96, 90, 0.04, 1.8, 0.035, hit_length, 14);
    const auto step_frames = rate / 4; // 16th note at 120 BPM.
    const std::array<std::array<std::size_t, 16>, 4> patterns{{
        {{0, 6, 8, 10, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16}},
        {{4, 12, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16}},
        {{0, 2, 4, 6, 8, 10, 12, 14, 16, 16, 16, 16, 16, 16, 16, 16}},
        {{14, 30, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16}},
    }};
    const auto total_steps = (frames + step_frames - 1) / step_frames;
    struct TrackProfile {
        std::array<float, 4> direct{};
        std::array<std::array<float, 2>, 4> bleed{}; // gains of the other kit pieces
        std::array<std::int64_t, 2> delay{};
        std::array<float, 2> reflection{};
        std::array<std::int64_t, 2> reflection_delay{};
        float noise{};
        bool invert{};
    };
    std::vector<TrackProfile> profiles(static_cast<std::size_t>(tracks));
    for (int i = 0; i < tracks; ++i) {
        auto& profile = profiles[static_cast<std::size_t>(i)];
        const bool small_kit = tracks == 3;
        const bool close = small_kit ? i == 0 : i < 6;
        const bool overhead = small_kit ? i == 1 : i >= 6 && i < 14;
        if (small_kit) {
            if (i == 0) {
                profile.direct = {0.55f, 0.42f, 0.25f, 0.28f};
                profile.delay = {0, 1};
                profile.reflection = {0.12f, 0.05f};
                profile.reflection_delay = {static_cast<std::int64_t>(rate * 0.011), static_cast<std::int64_t>(rate * 0.023)};
                profile.noise = 0.002f;
            } else if (i == 1) {
                profile.direct = {0.32f, 0.40f, 0.45f, 0.30f};
                profile.delay = {37, 5};
                profile.reflection = {0.18f, 0.08f};
                profile.reflection_delay = {static_cast<std::int64_t>(rate * 0.019), static_cast<std::int64_t>(rate * 0.041)};
                profile.noise = 0.003f;
            } else {
                profile.direct = {0.22f, 0.20f, 0.15f, 0.16f};
                profile.delay = {271, 19};
                profile.reflection = {0.30f, 0.18f};
                profile.reflection_delay = {static_cast<std::int64_t>(rate * 0.031), static_cast<std::int64_t>(rate * 0.067)};
                profile.noise = 0.006f;
                profile.invert = inverted_room;
            }
        } else if (close) {
            profile.direct[static_cast<std::size_t>(i % 4)] = 0.62f;
            profile.bleed[static_cast<std::size_t>((i + 1) % 4)] = {0.06f, 0.03f};
            profile.bleed[static_cast<std::size_t>((i + 2) % 4)] = {0.03f, 0.02f};
            profile.delay = {0, 1};
            profile.reflection = {0.16f, 0.07f};
            profile.reflection_delay = {static_cast<std::int64_t>(rate * 0.011 + i * 3),
                                        static_cast<std::int64_t>(rate * 0.023 + i * 5)};
            profile.noise = 0.0035f;
        } else if (overhead) {
            for (std::size_t piece = 0; piece < 4; ++piece)
                profile.direct[piece] = piece == 2 ? 0.22f : 0.26f;
            profile.delay = {small_kit ? 37 : static_cast<std::int64_t>(17 + (i - 6) * 7),
                             static_cast<std::int64_t>(29 + (i - 6) * 5)};
            profile.reflection = {0.22f, 0.12f};
            profile.reflection_delay = {static_cast<std::int64_t>(rate * 0.019 + i * 4),
                                        static_cast<std::int64_t>(rate * 0.041 + i * 6)};
            profile.noise = 0.0045f;
        } else {
            for (std::size_t piece = 0; piece < 4; ++piece)
                profile.direct[piece] = piece == 0 ? 0.18f : 0.12f;
            profile.delay = {small_kit ? 271 : static_cast<std::int64_t>(96 + (i - 14) * 23),
                             static_cast<std::int64_t>(151 + (i - 14) * 19)};
            profile.reflection = {0.36f, 0.24f};
            profile.reflection_delay = {static_cast<std::int64_t>(rate * 0.031 + i * 7),
                                        static_cast<std::int64_t>(rate * 0.067 + i * 9)};
            profile.noise = 0.008f;
            profile.invert = inverted_room && (small_kit || i == 14);
        }
    }
    Project project{"Kit evidence", 120'000, 1000, {}};
    project.next_id = 9000;
    Track parent;
    parent.id = {1};
    parent.name = "Batteria";
    parent.role = TrackRole::instrument;
    project.tracks.push_back(parent);
    std::uint64_t next_region = 100;
    for (int i = 0; i < tracks; ++i) {
        const auto& profile = profiles[static_cast<std::size_t>(i)];
        auto buffer = [&] {
            std::vector<float> mixed(frames, 0.0f);
            for (std::size_t step = 0; step < total_steps; ++step) {
                for (std::size_t piece = 0; piece < 4; ++piece) {
                    const auto slot = step % 16;
                    const bool hit = std::ranges::find(patterns[piece], slot) != patterns[piece].end();
                    if (!hit) continue;
                    const auto at = static_cast<std::int64_t>(step * step_frames);
                    const auto gain = profile.direct[piece];
                    if (gain != 0)
                        add_at(mixed, kit.hits[piece], at + profile.delay[0], gain);
                    for (const auto side : {0, 1}) {
                        if (profile.reflection[side] > 0)
                            add_at(mixed, kit.hits[piece], at + profile.delay[side] + profile.reflection_delay[side],
                                   gain * profile.reflection[side] + (side == 0 ? 0 : profile.bleed[piece][1]));
                    }
                    for (const auto other : {0, 1}) {
                        if (profile.bleed[piece][other] <= 0) continue;
                        const auto victim = static_cast<std::size_t>((piece + 1 + other) % 4);
                        add_at(mixed, kit.hits[victim], at + profile.delay[other] + 13,
                               profile.bleed[piece][other]);
                    }
                }
            }
            std::mt19937 random(static_cast<unsigned>(1000 + i));
            std::uniform_real_distribution<float> noise(-profile.noise, profile.noise);
            for (auto& sample : mixed) sample += noise(random);
            if (profile.invert)
                for (auto& sample : mixed) sample = -sample;
            return mixed;
        }();
        const auto content = AssetMedia::create(rate, 1, buffer);
        project.assets.push_back({{static_cast<std::uint64_t>(i + 1)}, "Mic " + std::to_string(i + 1), content->metadata(),
                                  content, AssetAvailability::available, {}});
        Track mic;
        mic.id = {static_cast<std::uint64_t>(i + 2)};
        mic.name = "Mic " + std::to_string(i + 1);
        mic.role = TrackRole::microphone;
        mic.parent = {1};
        mic.output = {1};
        mic.regions.push_back({{next_region++}, {static_cast<std::uint64_t>(i + 1)}, {0}, 0, frames});
        project.tracks.push_back(std::move(mic));
    }
    project.next_asset_id = static_cast<std::uint64_t>(tracks + 1);
    return project;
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
    for (std::size_t bin = 1; bin < samples.size() / 2; ++bin) {
        const auto frequency = static_cast<double>(bin) * df;
        for (std::size_t band = 0; band < edges.size(); ++band)
            if (frequency >= edges[band].first && frequency < edges[band].second) {
                power[band] += std::norm(spectrum[bin]);
                break;
            }
    }
    return power;
}

void print_kit(unsigned rate) {
    const std::size_t frames = 1u << 18;
    const auto project = kit_project(rate, frames, 3, true);
    PhaseRequest request;
    request.tracks = {TrackId{2}, TrackId{3}, TrackId{4}};
    request.range = {Tick{0}, Tick{1920}};
    request.curves = {{TrackId{2}, TrackId{3}}, {TrackId{2}, TrackId{4}}};
    const auto result = analyze_phase(project, request);
    const auto& close = project.assets[0].content->samples();
    const auto& overhead = project.assets[1].content->samples();
    const auto& room = project.assets[2].content->samples();
    const auto actual_sum = [&](const std::span<const float>& a, const std::span<const float>& b) {
        std::vector<float> sum(a.size());
        for (std::size_t i = 0; i < a.size(); ++i) sum[i] = a[i] + b[i];
        return sum;
    };
    for (const auto& pair : result.pairs) {
        if (pair.measurements.empty()) continue;
        if (pair.from != TrackId{2} && pair.to != TrackId{2}) continue;
        const auto& measurement = pair.measurements.front();
        const bool uses_room = pair.from == TrackId{4} || pair.to == TrackId{4};
        const auto& other = uses_room ? room : overhead;
        const auto power_a = band_power(std::vector<float>(close.begin(), close.end()), rate);
        const auto power_b = band_power(std::vector<float>(other.begin(), other.end()), rate);
        const auto power_sum = band_power(actual_sum(close, other), rate);
        double worst_curve = 0, total_curve = 0, worst_summary = 0, total_summary = 0;
        std::size_t count = 0;
        for (std::size_t band = 0; band < measurement.curve.bands.size(); ++band) {
            const auto& curve_band = measurement.curve.bands[band];
            if (!curve_band.assessable) continue;
            const auto actual = 10.0 * std::log10(std::max(1e-12, power_sum[band] / std::max(power_a[band] + power_b[band], 1e-30)));
            const auto error = std::abs(curve_band.now_db - actual);
            worst_curve = std::max(worst_curve, error);
            total_curve += error;
            const auto summary_error = std::abs(measurement.bands[band].now_db - actual);
            worst_summary = std::max(worst_summary, summary_error);
            total_summary += summary_error;
            ++count;
        }
        std::cout << "kit rate=" << rate << " pair=" << (uses_room ? "close-room" : "close-overhead")
                  << " clear=" << (measurement.clear ? 1 : 0)
                  << " strength=" << std::setprecision(2) << measurement.strength
                  << " clarity=" << measurement.clarity
                  << " delayFrames=" << std::fixed << std::setprecision(2) << measurement.recorded_delay_frames
                  << " inverted=" << (measurement.inverted ? 1 : 0)
                  << " sumDb=" << std::setprecision(2) << measurement.sum_level_db
                  << " bands=" << count
                  << " curveMaxDb=" << std::setprecision(3) << worst_curve
                  << " curveMeanDb=" << (count ? total_curve / static_cast<double>(count) : 0.0)
                  << " summaryMaxDb=" << worst_summary
                  << " summaryMeanDb=" << (count ? total_summary / static_cast<double>(count) : 0.0) << '\n';
    }
}

void print_bench(unsigned rate, int seconds, int tracks, int curves, const std::string& mode, const std::string& out) {
    const auto frames = static_cast<std::size_t>(seconds) * rate;
    const auto project = kit_project(rate, frames, tracks);
    auto request_tracks = std::vector<TrackId>{};
    for (int i = 0; i < tracks; ++i) request_tracks.push_back(TrackId{static_cast<std::uint64_t>(i + 2)});
    std::uint64_t audio_bytes = 0;
    for (const auto& asset : project.assets) audio_bytes += asset.metadata.frames * asset.metadata.channels * sizeof(float);
    PhaseRequest request;
    request.tracks = request_tracks;
    request.reference = request_tracks.front();
    const auto requested_seconds = mode == "cut" ? std::min(seconds, 5) : seconds;
    request.range = {Tick{0}, Tick{static_cast<std::int64_t>(requested_seconds) * 1920}};
    for (int i = 0; i < curves && i < 64; ++i) {
        const auto first = static_cast<std::size_t>(i % std::max(1, tracks - 1));
        const auto second = static_cast<std::size_t>((first + 1 + static_cast<std::size_t>(i) / std::max(1, tracks - 1)) % static_cast<std::size_t>(tracks));
        if (first == second) continue;
        request.curves.emplace_back(request_tracks[first], request_tracks[second]);
    }
    std::ranges::sort(request.curves);
    request.curves.erase(std::unique(request.curves.begin(), request.curves.end()), request.curves.end());
    request.revision = 0;
    const auto baseline = memory_now();
    std::atomic<std::size_t> progress_events{0};
    const auto started = std::chrono::steady_clock::now();
    const auto result = analyze_phase(project, request, {}, [&](double fraction) {
        (void) fraction;
        progress_events.fetch_add(1, std::memory_order_relaxed);
    });
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    const auto after = memory_now();
    std::uint64_t json_bytes = 0;
    if (!out.empty()) {
        std::ofstream file(out, std::ios::binary);
        write_phase_result(file, result);
        file.close();
        json_bytes = std::filesystem::file_size(out);
    }
    std::size_t measurements = 0, bands = 0;
    for (const auto& pair : result.pairs) {
        measurements += pair.measurements.size();
        for (const auto& measurement : pair.measurements) bands += measurement.bands.size();
    }
    std::cout << "bench rate=" << rate << " mode=" << mode << " seconds=" << requested_seconds << " tracks=" << tracks
              << " pairs=" << result.pairs.size() << " measurements=" << measurements << " bands=" << bands
              << " curves=" << request.curves.size() << " wallMs=" << std::fixed << std::setprecision(1) << elapsed
              << " baselineMb=" << std::setprecision(1) << baseline.workingMb << " peakMb=" << after.peakMb
              << " privateMb=" << after.privateMb << " progressEvents=" << progress_events.load()
              << " audioBytes=" << audio_bytes << " jsonBytes=" << json_bytes << '\n';
}

void print_cancel(unsigned rate, int seconds, int tracks, const std::string& stage) {
    const auto frames = static_cast<std::size_t>(seconds) * rate;
    const auto project = kit_project(rate, frames, tracks);
    std::vector<TrackId> request_tracks;
    for (int i = 0; i < tracks; ++i) request_tracks.push_back(TrackId{static_cast<std::uint64_t>(i + 2)});
    PhaseRequest request;
    request.tracks = request_tracks;
    request.reference = request_tracks.front();
    request.range = {Tick{0}, Tick{static_cast<std::int64_t>(seconds) * 1920}};
    const bool curve_stage = stage == "curve";
    if (curve_stage) {
        for (int i = 0; i < 64; ++i) {
            const auto first = static_cast<std::size_t>(i % (tracks - 1));
            const auto second = static_cast<std::size_t>((first + 1) % static_cast<std::size_t>(tracks));
            request.curves.emplace_back(request_tracks[first], request_tracks[second]);
        }
        std::ranges::sort(request.curves);
        request.curves.erase(std::unique(request.curves.begin(), request.curves.end()), request.curves.end());
    }
    request.revision = 0;
    std::atomic<double> progress{0.0};
    std::atomic<bool> running{true};
    std::stop_source stop;
    const auto threshold = curve_stage ? 0.85 : 0.25;
    std::future<void> future = std::async(std::launch::async, [&] {
        try {
            (void) analyze_phase(project, request, stop.get_token(), [&](double fraction) { progress.store(fraction); });
        } catch (const AudioCancelled&) {
        }
        running.store(false);
    });
    const auto search = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (running.load() && progress.load() < threshold && std::chrono::steady_clock::now() < search)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto fraction = progress.load();
    const auto requested = std::chrono::steady_clock::now();
    stop.request_stop();
    future.get();
    const auto latency = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - requested).count();
    std::cout << "cancel rate=" << rate << " stage=" << stage << " tracks=" << tracks << " seconds=" << seconds
              << " progressAtStop=" << std::fixed << std::setprecision(3) << fraction
              << " latencyMs=" << std::setprecision(2) << latency << '\n';
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "usage: kj-phase-bench kit RATE | bench RATE SECONDS TRACKS CURVES whole|cut OUT | cancel RATE SECONDS TRACKS summary|curve\n";
            return 2;
        }
        const std::string mode = argv[1];
        if (mode == "kit") {
            const auto rate = static_cast<unsigned>(std::stoul(argv[2]));
            print_kit(rate);
        } else if (mode == "bench") {
            const auto rate = static_cast<unsigned>(std::stoul(argv[2]));
            const auto seconds = std::stoi(argv[3]);
            const auto tracks = std::stoi(argv[4]);
            const auto curves = std::stoi(argv[5]);
            const std::string part = argv[6];
            const std::string out = argc > 7 ? argv[7] : std::string();
            print_bench(rate, seconds, tracks, curves, part, out);
        } else if (mode == "cancel") {
            const auto rate = static_cast<unsigned>(std::stoul(argv[2]));
            const auto seconds = std::stoi(argv[3]);
            const auto tracks = std::stoi(argv[4]);
            print_cancel(rate, seconds, tracks, argv[5]);
        } else {
            std::cerr << "unknown mode: " << mode << '\n';
            return 2;
        }
        return 0;
    } catch (const Error& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
