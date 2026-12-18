#include <kj/composition.hpp>
#include <kj/native/drive.hpp>
#include <kj/native/poly_synth.hpp>
#include <kj/native/reference_sine.hpp>
#include <kj/native/sampler.hpp>

namespace kj {
DeviceCatalog make_application_devices() {
    const auto& reference = native::reference_sine();
    DeviceCatalog devices{{&reference, &native::poly_synth(), &native::sampler()}, reference.id, native::historical_sine()};
    devices.register_effect(native::drive());
    return devices;
}
}
