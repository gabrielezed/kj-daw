#pragma once

#include <kj/project.hpp>

#include <memory>
#include <span>
#include <stop_token>
#include <vector>

namespace kj {

// The source window of a region with its stretch and pitch applied: interleaved at the asset's rate and channel count,
// played_frames(region) long and in source order, so a reversed region still reads it backwards. Regions that play their
// source unchanged return null. Works for as long as the audio needs, so call it from a worker; results are cached.
std::shared_ptr<const std::vector<float>> stretch_region(const AudioRegion&, const std::shared_ptr<const AudioAssetContent>&,
                                                         std::stop_token = {});

} // namespace kj
