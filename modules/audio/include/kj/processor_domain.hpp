#pragma once

#include <kj/devices.hpp>
#include <atomic>
#include <functional>
#include <chrono>

namespace kj {

// A single-use receipt. The consumer must match the generation before using the immutable result.
struct ProcessorCapture {
    std::uint64_t generation{};
    std::shared_ptr<const DeviceState> state;
    std::atomic<bool> complete{};
};

struct ProcessorRelease {
    std::unique_ptr<RetainedProcessor> instance;
    ProcessorAffinity affinity{};
    bool active{};
    std::shared_ptr<ProcessorCapture> capture;
    std::chrono::steady_clock::time_point withdrawn{};
};

// Scoped to a host. Outlives all its preparation, rendering and publication handles.
class ProcessorDomain {
public:
    // Three complete graphs of 64 instruments and 64 inserts: the active one, its replacement and an audition (ADR-064).
    static constexpr std::size_t capacity = 384;
    ProcessorDomain();
    ~ProcessorDomain();
    ProcessorDomain(const ProcessorDomain&) = delete;
    ProcessorDomain& operator=(const ProcessorDomain&) = delete;

    void service(unsigned budget = 8);
    std::size_t outstanding() const;
    std::size_t peak() const;
    std::size_t waiting() const;
    std::uint64_t longest_owner_us() const;
    std::uint64_t longest_retirement_us() const;
    std::size_t peak_retiring() const;
private:
    friend struct ProcessorLease;
    void reserve();
    void invoke(std::stop_token, std::function<void()>);
    void retire(ProcessorRelease) noexcept;
    struct Impl;
    std::unique_ptr<Impl> impl;
};

struct ProcessorLease : ProcessorRelease {
    ProcessorDomain* domain{};
    ProcessorTiming acquire(const InstrumentProvider&, const DeviceState&, ProcessorSetup,
                            ProcessorDomain*, std::stop_token);
    // Quiescent instance only: the caller guarantees no concurrent process().
    void clear(std::stop_token = {});
    ~ProcessorLease();
};
}
