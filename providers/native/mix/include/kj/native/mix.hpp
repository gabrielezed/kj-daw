#pragma once
#include <kj/devices.hpp>

namespace kj::native {
InstrumentProvider gate();
InstrumentProvider filter();
InstrumentProvider delay();
InstrumentProvider reverb();
}
