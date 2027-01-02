#include "panels.hpp"

#include <compressor/panel/compressor_panel.hpp>
#include <convolver/panel/convolver_panel.hpp>
#include <distortion/panel/distortion_panel.hpp>
#include <drum/panel/drum_panel.hpp>
#include <envelope/panel/envelope_panel.hpp>
#include <equalizer/panel/equalizer_panel.hpp>
#include <limiter/panel/limiter_panel.hpp>
#include <mix/panel/delay_panel.hpp>
#include <modulation/panel/modulation_panel.hpp>
#include <multiband/panel/multiband_panel.hpp>
#include <wave_synth/panel/wave_panel.hpp>

namespace kj {
ui::DevicePanels make_application_panels() {
    ui::DevicePanels panels;
    panels.add("kj.wave-synth", native::make_wave_synth_panel);
    panels.add("kj.compressor", native::make_compressor_panel);
    panels.add("kj.convolver", native::make_convolver_panel);
    panels.add("kj.distortion", native::make_distortion_panel);
    panels.add("kj.drum", native::make_drum_panel);
    panels.add("kj.envelope", native::make_envelope_panel);
    panels.add("kj.eq", native::make_equalizer_panel);
    panels.add("kj.limiter", native::make_limiter_panel);
    panels.add("kj.delay", native::make_delay_panel);
    panels.add("kj.modulation", native::make_modulation_panel);
    panels.add("kj.multiband", native::make_multiband_panel);
    return panels;
}
}
