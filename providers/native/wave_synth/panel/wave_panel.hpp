#pragma once

#include "inspector/DevicePanel.hpp"

namespace kj::native {

// The dedicated desktop editor of Wave Synth (section 13 of the specification).
std::unique_ptr<ui::DevicePanel> make_wave_synth_panel(ui::DevicePanelHost host);

} // namespace kj::native
