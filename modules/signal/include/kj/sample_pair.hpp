#pragma once

#include <kj/sample_analysis.hpp>

// ADR-093: how two recordings of the same sound relate. It depends only on `foundation`. Never call it from the audio thread.
namespace kj {

inline constexpr unsigned sample_pair_version = 1;
inline constexpr double sample_pair_reach_seconds = 0.030; // About ten metres of air either way.

struct SamplePair {
    double delay{};     // Frames, in quarters: the same sound is this much later in `b` than in `a`.
    bool inverted{};    // One recording moves the other way.
    double strength{};  // From 0 to 1: how much of the two sounds agrees at that delay.
    double clarity{};   // From 0 to 1: how far the best match of the other polarity falls behind.
};

// Compares the range of `a` with `b` around the frame shift where their sound is expected. Both have the same rate.
// Loud moments count most, because whitening the spectrum locks onto what bleeds from other instruments.
SamplePair compare_samples(const SampleView& a, const SampleView& b, double shift);

} // namespace kj
