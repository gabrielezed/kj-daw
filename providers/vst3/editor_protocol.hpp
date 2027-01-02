#pragma once

#include "isolation.hpp"
#include "../common/editor_protocol.hpp"

namespace kj::vst3::isolation::presentation {
using ::kj::hosting::presentation::protocol;
using ::kj::hosting::presentation::Action;
using ::kj::hosting::presentation::Verdict;
using ::kj::hosting::presentation::Ticket;
using ::kj::hosting::presentation::Decision;
using ::kj::hosting::presentation::Command;
using ::kj::hosting::presentation::Reply;
using ::kj::hosting::presentation::Capture;
using ::kj::hosting::presentation::Bridge;
using ::kj::hosting::presentation::require_frame;
using ::kj::hosting::presentation::action_of;
using ::kj::hosting::presentation::validate;
using ::kj::hosting::presentation::Baseline;
using ::kj::hosting::presentation::Edits;
using ::kj::hosting::presentation::Link;
} // namespace kj::vst3::isolation::presentation
