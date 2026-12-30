#include <kj/midi_output.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace kj {
void midi_sender_wait() noexcept {
#ifdef _WIN32
    struct Timer {
        // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, supported by current Windows.
        HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002, TIMER_MODIFY_STATE | SYNCHRONIZE);
        Timer() noexcept { if (!handle) handle = CreateWaitableTimerW(nullptr, FALSE, nullptr); }
        ~Timer() { if (handle) CloseHandle(handle); }
    };
    thread_local Timer timer;
    if (timer.handle) {
        LARGE_INTEGER due{};
        due.QuadPart = -2500; // Relative 250 microseconds, in 100 ns units.
        if (SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE)) {
            if (WaitForSingleObject(timer.handle, INFINITE) == WAIT_OBJECT_0) return;
        }
    }
#endif
    std::this_thread::sleep_for(std::chrono::microseconds{250});
}
}
