// MIX-013 (#332): desktop verification of the phase job across the live endpoint.
#include "workspace/Workspace.hpp"

#include <kj/asset_media.hpp>
#include <kj/phase.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <sstream>
#include <thread>
#include <vector>

namespace kj::ui {
namespace {

constexpr unsigned phase_rate = 48'000;

void need(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<float> drums(std::size_t frames, double tone, unsigned seed) {
    std::vector<float> result(frames);
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> noise(-1, 1), late(-600, 600);
    for (double at = 2000; at < static_cast<double>(frames); at += phase_rate / 2.0 + late(random))
        for (std::size_t i = 0; i < static_cast<std::size_t>(phase_rate / 4) && static_cast<std::size_t>(at) + i < frames; ++i) {
            const auto t = static_cast<double>(i) / phase_rate;
            result[static_cast<std::size_t>(at) + i] += static_cast<float>(
                0.4 * std::sin(2 * std::numbers::pi * tone * t) * std::exp(-t / 0.06) +
                0.35 * noise(random) * std::exp(-t / 0.04));
        }
    return result;
}

std::vector<float> delayed(const std::vector<float>& source, int delay, bool invert) {
    std::vector<float> result(source.size());
    for (std::size_t i = 0; i < source.size(); ++i) {
        const auto value = i >= static_cast<std::size_t>(std::max(0, delay)) ? source[i - static_cast<std::size_t>(std::max(0, delay))] : 0.0f;
        result[i] = invert ? -0.85f * value : value;
    }
    return result;
}

std::shared_ptr<const AudioAssetContent> content(const std::vector<float>& samples) {
    return AssetMedia::create(phase_rate, 1, samples);
}

AudioAsset asset(AudioAssetId id, const char* name, const std::shared_ptr<const AudioAssetContent>& samples) {
    return {id, name, samples->metadata(), samples, AssetAvailability::available, {}};
}

Project grid_project(std::size_t frames, int mics) {
    const auto source = drums(frames, 195, 11);
    const auto later = delayed(source, 48, true);
    const auto other = drums(frames, 55, 12);
    auto first = content(source), second = content(later), third = content(other);
    Project project{"Phase verification", 120'000, 1000, {}};
    project.assets.push_back(asset({1}, "Top", first));
    project.assets.push_back(asset({2}, "Bottom", second));
    project.assets.push_back(asset({3}, "Kick", third));
    project.next_asset_id = 4;
    Track kit;
    kit.id = {1};
    kit.name = "Kit";
    kit.role = TrackRole::instrument;
    project.tracks.push_back(kit);
    std::uint64_t region_id = 100;
    for (int index = 0; index < mics; ++index) {
        Track mic;
        mic.id = {static_cast<std::uint64_t>(index + 2)};
        mic.name = "Mic " + std::to_string(index + 1);
        mic.role = TrackRole::microphone;
        mic.parent = {1};
        mic.output = {1};
        const auto asset_id = static_cast<std::uint64_t>(index % 3 + 1);
        mic.regions.push_back({{region_id++}, {asset_id}, {0}, 0, static_cast<std::uint64_t>(frames)});
        project.tracks.push_back(std::move(mic));
    }
    Track scratch;
    scratch.id = {static_cast<std::uint64_t>(mics + 2)};
    scratch.name = "Scratch";
    project.tracks.push_back(scratch);
    return project;
}

} // namespace

int Workspace::verify_phase_live(const juce::File& folder) {
    try {
        if (!folder.isDirectory()) folder.createDirectory();
        need(folder.isDirectory(), "Missing phase live verification directory");
        setSize(1280, 800);
        state.replace(grid_project(phase_rate * 4, 6));
        setSize(1280, 800);
        dispatch(live_enable);
        need(live.enabled(), "Could not enable the local live endpoint");
        {
            std::ostringstream expected;
            PhaseRequest request;
            request.tracks = {TrackId{2}, TrackId{3}};
            request.reference = TrackId{2};
            request.range = {Tick{0}, Tick{7680}};
            request.revision = state.view.revision;
            request.curves = {{TrackId{2}, TrackId{3}}};
            write_phase_result(expected, analyze_phase(*state.view.project, request));
            folder.getChildFile("expected.json").replaceWithText(expected.str());
        }
        need(folder.getChildFile("ready").create().wasOk(), "Could not announce the phase live endpoint");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
        while (std::chrono::steady_clock::now() < deadline) {
            live.tick();
            if (const auto pending = live.pending()) live.decide(pending->ticket, true, true);
            if (folder.getChildFile("stop").existsAsFile()) return 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "Phase live verification: " << error.what() << '\n';
        return 1;
    }
}

} // namespace kj::ui
