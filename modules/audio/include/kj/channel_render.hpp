#pragma once

#include <kj/render.hpp>

#include <functional>
#include <span>

namespace kj {

// RENDER-001 (ADR-075): one track, group or the master as audio, to be used as a new asset of the same project.
struct ChannelRenderRequest {
    std::uint64_t channel{};        // Track or group ID, or zero for the master.
    bool before_effects{};          // The instrument, the items or the sum that arrives. Otherwise after inserts, volume and pan.
    std::optional<TickRange> range{}; // Unset: from the start to the end of what the channel plays.
    // MIDI clips and audio items of the track that are heard alone. Unset range: the span they cover.
    std::vector<std::uint64_t> items{};
    bool tail{true};                // Keeps the sound that rings past the end. Later material never sounds in it.
    unsigned sample_rate{48'000};
    class ProcessorDomain* domain{}; // Host outlives the render.
};

struct ChannelRender {
    TickRange ticks;
    unsigned sample_rate{}, channels{}; // One channel when both sides are identical.
    std::vector<float> samples;         // Interleaved, never clipped.
    std::uint64_t tail_frames{};        // Kept after the end of the range.
    bool tail_truncated{};              // Still sounding where the longest tail ends.
    double peak{};
    std::uint64_t frames() const noexcept { return channels ? samples.size() / channels : 0; }
};

struct ChannelRenderProgress { std::uint64_t completed{}, total{}; };

// The ticks a request covers. Throws when the channel or an item does not exist, nothing plays there, or the result
// would not fit in the project's audio memory. Cheap enough to check a request before it is queued.
TickRange channel_render_range(const Project&, const ChannelRenderRequest&);

// Renders from an immutable project, on the calling thread. Every solo is ignored, and so is the mute of the track itself.
ChannelRender render_channel(const Project&, const ChannelRenderRequest&, const DeviceCatalog&, std::stop_token = {},
                             const std::function<void(ChannelRenderProgress)>& progress = {});

} // namespace kj
