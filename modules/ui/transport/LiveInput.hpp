#pragma once

#include "../core/Text.hpp"
#include <kj/latency_probe.hpp>
#include <kj/metronome.hpp>
#include <kj/monitoring.hpp>
#include <kj/recording.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace kj::ui {

inline constexpr int max_recording_offset = 4800; // Frames that the musician can add or take away by hand.

// Hands objects from the message thread to the audio thread. The audio thread protects what it uses, and only the message
// thread deletes, so neither waits for the other.
template<class Item> class Handover {
    static_assert(std::atomic<Item*>::is_always_lock_free);

public:
    // Message thread.
    void publish(std::unique_ptr<Item> next) {
        if (current_) retired_.push_back(std::move(current_));
        current_ = std::move(next);
        offered_.store(current_.get());
        collect();
    }
    void collect() {
        const auto* used = hazard_.load();
        std::erase_if(retired_, [used](const auto& item) { return item.get() != used; });
    }
    Item* current() const noexcept { return current_.get(); }
    // Whether the audio thread still holds something that was withdrawn.
    bool busy() const noexcept { return !retired_.empty(); }

    // Audio thread. Null when there is nothing, or when publications come faster than this can follow.
    Item* acquire() noexcept {
        auto* item = offered_.load();
        hazard_.store(item);
        for (int attempt = 0; attempt < 8 && offered_.load() != item; ++attempt) hazard_.store(item = offered_.load());
        if (item && offered_.load() == item) return item;
        hazard_.store(nullptr);
        return nullptr;
    }
    void release() noexcept { hazard_.store(nullptr); }

private:
    std::unique_ptr<Item> current_;
    std::vector<std::unique_ptr<Item>> retired_;
    std::atomic<Item*> offered_{}, hazard_{};
};

// What the musician asked a take to cover (ADR-117). `heard` replaces the project in playback until the take ends, so that the
// items under the range are silent while their replacement is recorded.
struct RecordingPlan {
    RecordingMode mode{};
    Tick from{}, to{};
    std::shared_ptr<const Project> heard{};
};

// One recording while it runs. The recorder never belongs to the audio thread, which only fills it.
struct RunningTake {
    TakeRecorder recorder;
    Tick origin;
    std::int64_t delay{};  // Frames from the output that the musician answers to until the input that holds the answer.
    std::uint64_t tail{};  // Frames that are still on their way when playback stops.
    std::uint64_t next{};  // Audio thread: the arrangement frame that continues the take.
    unsigned rate{};
    int dropouts{};        // Of the device when the take began, -1 when it does not count them.
    // ADR-117: the arrangement frames between which the callback records. Music plays before and after them.
    std::uint64_t from{}, until{~std::uint64_t{}};
    std::uint64_t loop{};  // Frames of one pass, zero without a loop.
    std::atomic<std::uint64_t> began{}; // The arrangement frame of the first sample.
    std::atomic<bool> abandoned{};      // Stopped before the first sample.
};

// What a take left behind, for the project.
struct FinishedTake {
    std::vector<TakeRecorder::Take> takes;
    Tick origin;
    std::int64_t delay{};
    unsigned rate{};
    std::uint64_t frames{}, lost{};
    int dropouts{}; // Interruptions that the device reported during the take.
    bool reached_limit{};
    std::string failure;
    RecordingPlan plan{};
    std::uint64_t began{}, loop{}, completed{}; // The frame of the first sample, the frames of a pass, and the silence that ends the last one.
};

// The measurement of the round trip through a cable. The audio thread fills it and a worker reads it afterwards.
struct RunningProbe {
    RunningProbe(unsigned rate, unsigned number) : probe(rate), input(number) {}
    LatencyProbe probe;
    unsigned input;
    std::atomic<bool> heard{}, done{};
    std::optional<MeasuredLatency> result;
    juce::String failure;
    std::jthread worker;
};

// The highest level of each input, for its LED.
class InputLevels {
public:
    static constexpr std::size_t capacity = max_recording_input;
    void update(const float* const* inputs, std::size_t count, std::size_t frames, unsigned rate) noexcept {
        const auto fall = std::exp(-static_cast<float>(frames) / (0.25f * static_cast<float>(std::max(1u, rate))));
        for (std::size_t input = 0; input < std::min(count, capacity); ++input) {
            float peak = levels_[input].load(std::memory_order_relaxed) * fall;
            if (inputs && inputs[input])
                for (std::size_t i = 0; i < frames; ++i) peak = std::max(peak, std::abs(inputs[input][i]));
            levels_[input].store(peak >= 0.0001f ? peak : 0.0f, std::memory_order_relaxed);
        }
    }
    void clear() noexcept { for (auto& level : levels_) level.store(0, std::memory_order_relaxed); }
    float at(std::size_t input) const noexcept { return input < capacity ? levels_[input].load(std::memory_order_relaxed) : 0.0f; }

private:
    std::array<std::atomic<float>, capacity> levels_{};
};

} // namespace kj::ui
