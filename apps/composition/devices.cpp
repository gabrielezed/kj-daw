#include <kj/composition.hpp>
#include <kj/native/compressor.hpp>
#include <kj/native/convolver.hpp>
#include <kj/native/distortion.hpp>
#include <kj/native/drive.hpp>
#include <kj/native/drum.hpp>
#include <kj/native/envelope.hpp>
#include <kj/native/equalizer.hpp>
#include <kj/native/limiter.hpp>
#include <kj/native/mix.hpp>
#include <kj/native/modulation.hpp>
#include <kj/native/multiband.hpp>
#include <kj/native/poly_synth.hpp>
#include <kj/native/reference_sine.hpp>
#include <kj/native/sampler.hpp>
#include <kj/native/step_gate.hpp>
#include <kj/native/wave_synth.hpp>

namespace kj {
DeviceCatalog make_application_devices() {
    const auto& reference = native::reference_sine();
    DeviceCatalog devices{{&reference, &native::poly_synth(), &native::sampler(), &native::wave_synth(), &native::drum()},
                          reference.id, native::historical_sine()};
    devices.register_effect(native::drive());
    for (auto make : {native::gate, native::compressor, native::filter, native::equalizer, native::delay, native::reverb,
                      native::limiter, native::distortion, native::step_gate,
                      native::multiband, native::envelope, native::convolver, native::modulation})
        devices.admit_effect(std::make_shared<InstrumentProvider>(make()));
    return devices;
}
}
