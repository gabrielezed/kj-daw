#pragma once

#include <kj/sound_tags.hpp>

namespace kj::sample {

// ADR-116: what makes the sound. Both answers rest on the same measurements, and `family` often holds where the
// class is not clear.
struct SoundSource {
    std::optional<Tag<SoundFamily>> family{};
    std::optional<Tag<SoundClass>> source{};
};
SoundSource classify(const SampleView&, const SampleNotes&, std::span<const SampleCut> attacks, std::stop_token);

} // namespace kj::sample
