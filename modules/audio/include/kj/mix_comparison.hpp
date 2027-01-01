#pragma once

#include <kj/channel_render.hpp>

#include <array>
#include <memory>
#include <optional>
#include <string>

namespace kj {

// VARIANT-004 (ADR-129): two versions of a mix, rendered once each and then heard side by side.
struct MixRender {
    ChannelRender audio;
    std::optional<double> lufs{}; // Integrated loudness. Null for a mix that is too quiet or too short to measure.
};
// The whole mix with every version at the same place, so the caller gives a range that covers both of them.
MixRender render_mix(const Project&, TickRange, unsigned sample_rate, const DeviceCatalog&, class ProcessorDomain* = nullptr,
                     std::stop_token = {}, const std::function<void(ChannelRenderProgress)>& progress = {});

// The integrated loudness of a recording. Null when it is too quiet or too short to measure.
std::optional<double> integrated_loudness(const AudioAssetContent&);

// A mix without audio is not there: the other one is then heard alone.
struct ComparedMix {
    std::string name;
    std::shared_ptr<const AudioAssetContent> audio;
    std::optional<double> lufs{};
};
using ComparedMixes = std::array<ComparedMix, 2>;

// Level Match lowers the louder one and never raises the other, so nothing clips that did not. In centi-dB.
std::array<int, 2> matched_levels(const ComparedMixes&);

// A project that plays only these renders, on the clock of `source`. The two projects of one comparison differ in what is
// muted and in gain, so a transport changes between them without another schedule, at the same sample.
std::shared_ptr<const Project> listening_project(const Project& source, Tick start, const ComparedMixes&, std::size_t heard, bool match);

} // namespace kj
