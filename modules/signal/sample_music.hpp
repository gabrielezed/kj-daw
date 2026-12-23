#pragma once

#include "sample_signal.hpp"

namespace kj::sample {

SampleKeys keys(const Signal&, const SampleNotes&, std::stop_token);
SampleCuts phrases(const Signal&, const std::vector<double>& levels, double shortest_pause);
// How much the spectrum rises in each frame.
std::vector<double> attack_curve(const Signal&, const std::vector<double>& levels, std::stop_token);
SampleCuts cuts(const Signal&, const std::vector<double>& levels, const SampleNotes&, const std::vector<double>& attacks);
std::vector<SampleTempo> tempos(const Signal&, const std::vector<double>& attacks, std::stop_token);

} // namespace kj::sample
