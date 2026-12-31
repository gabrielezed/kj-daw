#pragma once

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace kj {

// H1: disable x64 subnormal floats (FTZ + DAZ) on the calling thread and restore MXCSR on exit.
// The audio callback and every mix worker thread hold one for their working lifetime.
struct ScopedSubnormalGuard {
#if defined(__x86_64__) || defined(_M_X64)
    static constexpr unsigned ftz_daz_mask = 0x8040u; // FTZ (bit 15) | DAZ (bit 6)
    unsigned previous_;
    ScopedSubnormalGuard() noexcept : previous_(_mm_getcsr()) { _mm_setcsr(previous_ | ftz_daz_mask); }
    ~ScopedSubnormalGuard() noexcept { _mm_setcsr(previous_); }
#else
    ScopedSubnormalGuard() noexcept = default;
    ~ScopedSubnormalGuard() noexcept = default;
#endif
    ScopedSubnormalGuard(const ScopedSubnormalGuard&) = delete;
    ScopedSubnormalGuard& operator=(const ScopedSubnormalGuard&) = delete;
};

} // namespace kj
