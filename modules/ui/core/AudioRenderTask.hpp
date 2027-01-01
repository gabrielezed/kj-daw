#pragma once

#include <kj/asset_media.hpp>
#include <kj/channel_render.hpp>
#include <kj/rendered_audio.hpp>

#include <atomic>

namespace kj::ui {

// RENDER-001 (ADR-075): one background render of a channel into its own project. The worker writes the atomics and, as its
// last step, the outcome. The message thread then commits the one edit and publishes the fields below the outcome.
struct AudioRenderTask {
    enum class State { running, completed, cancelled, failed };

    ChannelRenderRequest request;
    RenderPlacement placement;
    std::shared_ptr<const Project> source; // The revision the audio comes from.
    std::uint64_t generation{};            // The open project it belongs to.
    bool requested_by_client{};            // Leaves the musician's selection and view alone.

    std::stop_source stop;                 // Until the commit, a stop leaves the project untouched.
    std::atomic_uint64_t completed{}, total{};

    struct Outcome {
        State state{State::completed};
        ChannelRender audio{}; // Without its samples, which are in the content.
        std::shared_ptr<const AudioAssetContent> content{};
        std::string error_code, error;
    } outcome;

    State state{State::running};
    ChannelRender audio{};
    AudioAssetMetadata media{};
    AudioAssetId asset{};
    std::uint64_t track{}, region{}; // Zero without a new track.
    Revision revision{};
    std::string error_code, error;

    void fail(const std::exception& e) {
        const auto* known = dynamic_cast<const Error*>(&e);
        outcome.error_code = known ? std::string(code_name(known->code)) : "internal";
        outcome.error = e.what();
        outcome.state = State::failed;
        outcome.content.reset();
    }

    // Everything that needs no message thread.
    void run(const DeviceCatalog& devices) {
        try {
            outcome.audio = render_channel(*source, request, devices, stop.get_token(), [this](ChannelRenderProgress progress) {
                total.store(progress.total, std::memory_order_relaxed);
                completed.store(progress.completed, std::memory_order_relaxed);
            });
            outcome.content = AssetMedia::create(outcome.audio.sample_rate, outcome.audio.channels, outcome.audio.samples,
                // A kept mix is for listening, so it takes less space when that loses nothing above full scale.
                placement.keep && outcome.audio.peak <= 1.0 ? AssetMedia::Encoding::pcm24 : AssetMedia::Encoding::float32);
            outcome.audio.samples = {};
        } catch (const AudioCancelled&) {
            outcome.state = State::cancelled;
        } catch (const std::exception& e) {
            fail(e);
        }
    }

    // Commits through `edit`, which runs one batch against the current revision, and publishes the result.
    template<class Edit> void finish(const Project& current, std::uint64_t open_generation, Edit edit) {
        if (state != State::running) return;
        if (outcome.state == State::completed) {
            if (stop.stop_requested() || generation != open_generation) outcome.state = State::cancelled;
            else {
                try {
                    const auto commands = placement_commands(current, *source, placement, outcome.audio.ticks.start, outcome.content);
                    const EditResult made = edit(commands);
                    asset = made.created_assets.at(0);
                    if (placement.place) {
                        track = made.created.at(0);
                        region = made.created.at(1);
                    }
                    revision = made.state.revision;
                    media = outcome.content->metadata();
                } catch (const std::exception& e) {
                    fail(e);
                }
            }
        }
        outcome.content.reset();
        audio = outcome.audio;
        error_code = outcome.error_code;
        error = outcome.error;
        source.reset();
        state = outcome.state;
    }
};

} // namespace kj::ui
