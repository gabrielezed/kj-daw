#pragma once
#include <kj/composition.hpp>

namespace kj::test {
inline const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}
}
