#pragma once

#include "Text.hpp"

#include <kj/asset_media.hpp>
#include <kj/mix_comparison.hpp>

#include <atomic>

namespace kj::ui {

// VARIANT-004: renders two versions of the song, one after the other, away from the message thread.
struct CompareTask {
    std::array<std::shared_ptr<const Project>, 2> projects; // What plays now, then the version beside it.
    std::optional<Command> choice;                          // Turns the first into the second. None beside a kept audio.
    std::optional<VariantId> kept;                          // The second is what this version keeps, and is not rendered.
    TickRange range{};
    unsigned rate{48'000};
    std::uint64_t generation{}; // The open project it belongs to.
    std::stop_source stop;
    std::atomic_uint64_t completed{}, total{};

    // Of the message thread once run() has returned.
    ComparedMixes mixes{};
    bool cancelled{};
    juce::String error;

    void run(const DeviceCatalog& devices, ProcessorDomain* domain) {
        try {
            const std::size_t renders = kept ? 1 : 2;
            if (kept) mixes[1].lufs = integrated_loudness(*mixes[1].audio);
            for (std::size_t i = 0; i < renders; ++i) {
                auto project = *projects[i];
                // The first render stays in memory, so the second one must fit beside it.
                if (i) project.assets.push_back({{project.next_asset_id++}, mixes[0].name, mixes[0].audio->metadata(), mixes[0].audio});
                auto mix = render_mix(project, range, rate, devices, domain, stop.get_token(), [&](ChannelRenderProgress progress) {
                    completed.store(progress.completed + i * progress.total, std::memory_order_relaxed);
                    total.store(progress.total * renders, std::memory_order_relaxed);
                });
                mixes[i].audio = AssetMedia::create(mix.audio.sample_rate, mix.audio.channels, mix.audio.samples);
                mixes[i].lufs = mix.lufs;
            }
        } catch (const AudioCancelled&) {
            cancelled = true;
        } catch (const std::exception& e) {
            error = error_text(e);
        }
    }
};

} // namespace kj::ui
