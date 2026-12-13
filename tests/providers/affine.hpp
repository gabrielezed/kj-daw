#pragma once
#include <kj/devices.hpp>
#include <atomic>
#include <thread>

namespace kj::test {
struct LifecycleTrace {
    std::thread::id owner;
    std::atomic<unsigned> attempts{}, acquired{}, prepared{}, activated{}, processed{}, captured{},
                          deactivated{}, destroyed{}, invalid{}, cancelled{}, resets{}, offline{}, live{};
    std::atomic<bool> hold{}, block_offline{}, hang{}, fail_create{}, fail_activation{}, in_prepare{};
    std::atomic<unsigned> delay_ms{}, release_ms{}, processing{}, held_calls{};
    std::atomic<bool> intercept{}, intercepted{};
    std::atomic<std::size_t> prepare_thread{}, process_thread{}, release_thread{};
};
inline LifecycleTrace trace;
std::size_t affine_size();
const InstrumentProvider& affine_fixture();
}
