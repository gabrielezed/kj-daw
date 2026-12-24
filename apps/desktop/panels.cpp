#include "panels.hpp"

#include <wave_synth/panel/wave_panel.hpp>

namespace kj {
ui::DevicePanels make_application_panels() {
    ui::DevicePanels panels;
    panels.add("kj.wave-synth", native::make_wave_synth_panel);
    return panels;
}
}
