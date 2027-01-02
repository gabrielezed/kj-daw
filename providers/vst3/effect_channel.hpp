#pragma once

#include "block_link.hpp"
#include "child_job.hpp"
#include "effect_host.hpp"
#include "internal.hpp"
#include "../common/child_peer.hpp"

namespace kj::vst3::isolation {
using ::kj::hosting::Reservation;
using ::kj::hosting::Shared;
using ::kj::hosting::View;
using ::kj::hosting::StartupExit;
using ::kj::hosting::limit_exit;
using ::kj::hosting::parent_matches;
using ::kj::hosting::check;
using ::kj::hosting::now;
using ::kj::hosting::frequency;

class Peer : public ::kj::hosting::Peer {
public:
    Peer(const ScanEntry& entry, const DeviceState& state, bool offline, bool editor = false)
        : ::kj::hosting::Peer(target_of(entry), state, ProcessorSetup{48000, frames_limit, 2, offline}, false, true, editor) {}

    Peer(const ScanEntry& entry, const DeviceState& state, ProcessorSetup setup, bool admission,
         bool probe = false, bool editor = false, HANDLE presentation_mapping = nullptr, bool inspect = false)
        : ::kj::hosting::Peer(target_of(entry), state, setup, admission, probe, editor, presentation_mapping, inspect) {}
};
} // namespace kj::vst3::isolation
