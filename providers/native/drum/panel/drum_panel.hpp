#pragma once

#include "inspector/DevicePanel.hpp"

namespace kj::native {

// The desktop panel of kj.drum (INST-004). Compiled only into the desktop application, unlike the engine.
std::unique_ptr<ui::DevicePanel> make_drum_panel(ui::DevicePanelHost host);

} // namespace kj::native
