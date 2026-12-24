#pragma once
#include <kj/devices.hpp>

namespace kj::native {
InstrumentProvider gate();
InstrumentProvider filter();
InstrumentProvider equalizer();
InstrumentProvider delay();
InstrumentProvider reverb();
}
