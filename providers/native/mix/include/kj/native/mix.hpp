#pragma once
#include <kj/devices.hpp>

namespace kj::native {
InstrumentProvider gate();
InstrumentProvider compressor();
InstrumentProvider filter();
InstrumentProvider equalizer();
InstrumentProvider delay();
InstrumentProvider reverb();
}
