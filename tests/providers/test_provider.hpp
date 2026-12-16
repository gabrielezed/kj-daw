#pragma once
#include <kj/devices.hpp>
#include <atomic>

namespace kj::test {
const InstrumentProvider& pulse_fixture();
const InstrumentProvider& memory_fixture();
inline std::atomic<unsigned> created{}, released{}, destroyed{}, callback_destructions{}, resets{};
inline std::atomic<bool> stall{}, entered{};
inline std::atomic<int> tail{8};
inline std::atomic<unsigned> latency{7};
inline DeviceCatalog provider_test_catalog() {
    const auto& provider = pulse_fixture();
    return {{&provider}, provider.id};
}
}
