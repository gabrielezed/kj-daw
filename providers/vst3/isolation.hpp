#pragma once

#include "../common/isolation.hpp"

namespace kj::vst3::isolation {
using ::kj::hosting::U32;
using ::kj::hosting::U64;
using ::kj::hosting::PluginFormat;
using ::kj::hosting::version;
using ::kj::hosting::frames_limit;
using ::kj::hosting::event_limit;
using ::kj::hosting::insert_delay_limit;
using ::kj::hosting::class_name_limit;
using ::kj::hosting::Kind;
using ::kj::hosting::Header;
using ::kj::hosting::header;
using ::kj::hosting::framed;
using ::kj::hosting::Start;
using ::kj::hosting::Ready;
using ::kj::hosting::valid;
using ::kj::hosting::Event;
using ::kj::hosting::Stereo;
using ::kj::hosting::Request;
using ::kj::hosting::Result;
using ::kj::hosting::clean;
using ::kj::hosting::receive;
} // namespace kj::vst3::isolation
