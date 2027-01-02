#pragma once

#include "isolation.hpp"
#include "../common/block_link.hpp"

namespace kj::vst3::isolation {
using ::kj::hosting::Phase;
using ::kj::hosting::Reason;
using ::kj::hosting::Signal;
using ::kj::hosting::Wait;
using ::kj::hosting::Health;
using ::kj::hosting::wait_limit;
using ::kj::hosting::hang_after;
using ::kj::hosting::BlockLink;
} // namespace kj::vst3::isolation
