#include "affine.hpp"
#include <chrono>

namespace kj::test {
namespace {
using namespace std::chrono_literals;
std::size_t thread_id() { return std::hash<std::thread::id>{}(std::this_thread::get_id()); }
void check_thread(bool owner) {
    if ((std::this_thread::get_id() == trace.owner) != owner) ++trace.invalid;
}

struct Affine final : RetainedProcessor {
    DeviceState state;
    bool offline;
    float level;
    int voices{};
    std::atomic<bool> busy{};
    bool active{};

    Affine(const DeviceState& config, ProcessorSetup setup)
        : state(config), offline(setup.offline),
          level(static_cast<float>(std::get<double>(*device_value(config, "level")))) {
        check_thread(true);
        ++trace.attempts;
        if (trace.fail_create) throw Error(ErrorCode::invalid, "Construction fixture failure");
        ++trace.acquired;
        if (offline) ++trace.offline;
        else ++trace.live;
    }
    void prepare(std::stop_token token) override {
        check_thread(false);
        trace.prepare_thread = thread_id();
        ++trace.prepared;
        trace.in_prepare = true;
        const auto until = std::chrono::steady_clock::now() + 1ms * trace.delay_ms.load();
        while (trace.hang) std::this_thread::sleep_for(1ms);
        ++trace.held_calls;
        while (trace.hold || (offline && trace.block_offline) || std::chrono::steady_clock::now() < until) {
            if (token.stop_requested()) { ++trace.cancelled; break; }
            std::this_thread::sleep_for(1ms);
        }
        --trace.held_calls;
    }
    ProcessorTiming activate() override {
        check_thread(true);
        if (trace.fail_activation) throw Error(ErrorCode::invalid, "Activation fixture failure");
        active = true;
        ++trace.activated;
        return {0, 0};
    }
    void reset() noexcept override { voices = 0; ++trace.resets; }
    void process(ProcessorContext, std::span<const ProcessorEvent> events, std::span<float> left,
                 std::span<float> right) noexcept override {
        if (busy.exchange(true) || !active) ++trace.invalid;
        check_thread(false);
        ++trace.processing;
        ++trace.processed;
        if (!offline) trace.process_thread = thread_id();
        if (!offline && trace.intercept.exchange(false)) {
            trace.intercepted = true;
            const auto deadline = std::chrono::steady_clock::now() + 500ms;
            while (trace.intercepted && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            if (trace.intercepted) ++trace.invalid;
        }
        for (std::size_t i = 0; i < left.size(); ++i) {
            while (!events.empty() && events.front().offset == i) {
                voices = std::max(0, voices + (events.front().on ? 1 : -1));
                events = events.subspan(1);
            }
            left[i] = voices ? level : 0;
            right[i] = -left[i] * 0.5f;
        }
        --trace.processing;
        busy = false;
    }
    DeviceState capture() const override {
        check_thread(true);
        if (busy || !active) ++trace.invalid;
        ++trace.captured;
        return state;
    }
    void deactivate() noexcept override {
        check_thread(false);
        if (busy || !active) ++trace.invalid;
        trace.release_thread = thread_id();
        std::this_thread::sleep_for(1ms * trace.release_ms.load());
        active = false;
        ++trace.deactivated;
    }
    ~Affine() override {
        check_thread(true);
        if (busy || active) ++trace.invalid;
        ++trace.destroyed;
    }
};

std::unique_ptr<RetainedProcessor> create_affine(const DeviceState& state, ProcessorSetup setup) {
    return std::make_unique<Affine>(state, setup);
}
}

std::size_t affine_size() { return sizeof(Affine); }

const InstrumentProvider& affine_fixture() {
    static constexpr ParameterDescriptor params[]{
        {"level", "Level", "", ParameterKind::continuous, 0.01, 0.5, 0.01, 0.25}};
    static constexpr InstrumentProvider provider{"test.affine", "Affine", 1, params, nullptr,
        nullptr, nullptr, {}, nullptr, 1, create_affine, {true, true, false, true, true}};
    return provider;
}
}
