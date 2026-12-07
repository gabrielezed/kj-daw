#pragma once
#include <kj/devices.hpp>

namespace kj::test {
const InstrumentProvider& pulse_fixture();
inline DeviceCatalog provider_test_catalog() {
    const auto& provider = pulse_fixture();
    return {{&provider}, provider.id};
}
}
