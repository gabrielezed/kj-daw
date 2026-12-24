#pragma once

#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <kj/session.hpp>

#include <functional>
#include <memory>

namespace kj {
class ProcessorDomain;
}

namespace kj::ui {

// How an item editor is heard, without knowing the transport.
struct ItemSound {
    std::function<bool(const AudioAsset&, const AssetAudition&)> play{};
    std::function<bool(std::shared_ptr<const Project>, TickRange)> play_version{}; // Another version of the project
    std::function<bool()> playing{};
    std::function<void()> stop{};
    std::function<void(Tick)> go{}; // Moves the playhead
    ProcessorDomain* domain{};
    std::function<void(const Command*)> level{}; // The gain of an item while it is dragged, or null when that ends
};

} // namespace kj::ui
