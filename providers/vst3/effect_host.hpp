#pragma once

#include "isolation.hpp"
#include "../common/host_protocol.hpp"
#include "../common/remote_host.hpp"

namespace kj::vst3::isolation {
using ::kj::hosting::Text;
using ::kj::hosting::Value;
using ::kj::hosting::Field;
using ::kj::hosting::Preset;
using ::kj::hosting::Description;
using ::kj::hosting::Question;
using ::kj::hosting::Display;
using ::kj::hosting::Answer;
using ::kj::hosting::Override;
using ::kj::hosting::Changes;
using ::kj::hosting::read_text;
using ::kj::hosting::decode;
using ::kj::hosting::encode_value;
using ::kj::hosting::put_text;
} // namespace kj::vst3::isolation
