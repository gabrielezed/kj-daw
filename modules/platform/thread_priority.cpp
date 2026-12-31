#include <kj/thread_priority.hpp>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <avrt.h>

namespace {
struct AvrtApi {
    HMODULE module{};
    decltype(&AvSetMmThreadCharacteristicsW) set{};
    decltype(&AvRevertMmThreadCharacteristics) revert{};

    AvrtApi() noexcept {
        module = LoadLibraryW(L"avrt.dll");
        if (!module) return;
        set = reinterpret_cast<decltype(set)>(reinterpret_cast<void*>(GetProcAddress(module, "AvSetMmThreadCharacteristicsW")));
        revert = reinterpret_cast<decltype(revert)>(reinterpret_cast<void*>(GetProcAddress(module, "AvRevertMmThreadCharacteristics")));
    }
};

const AvrtApi& avrt() noexcept {
    static const AvrtApi api;
    return api;
}
} // namespace
#else
#include <algorithm>
#include <pthread.h>
#include <sched.h>
#endif

namespace kj {

RealtimeThreadPriority::RealtimeThreadPriority() noexcept {
#ifdef _WIN32
    // MMCSS "Pro Audio" is the documented Windows path for audio work. If the service is
    // unavailable, keep the thread at the highest Windows priority instead. The DLL is loaded on
    // demand so the generic platform library needs no extra direct link.
    const auto& api = avrt();
    if (api.set) {
        DWORD task{};
        if (const HANDLE handle = api.set(L"Pro Audio", &task); handle != nullptr) {
            native_ = handle;
            raised_ = true;
            return;
        }
    }
    if (SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) != FALSE) raised_ = true;
#else
    // Requires CAP_SYS_NICE or RLIMIT_RTPRIO; callers treat refusal as a tuning loss, not an error.
    if (const int maximum = sched_get_priority_max(SCHED_FIFO); maximum > 0) {
        sched_param parameter{};
        parameter.sched_priority = std::min(70, maximum);
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &parameter) == 0) raised_ = true;
    }
#endif
}

RealtimeThreadPriority::~RealtimeThreadPriority() {
#ifdef _WIN32
    if (native_ != nullptr) {
        const auto& api = avrt();
        if (api.revert) api.revert(static_cast<HANDLE>(native_));
    }
#endif
}

} // namespace kj
