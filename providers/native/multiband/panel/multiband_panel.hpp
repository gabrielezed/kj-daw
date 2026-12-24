#pragma once

#include "inspector/DevicePanel.hpp"

namespace kj::native {

// The desktop panel of kj.multiband (MIX-007). Compiled only into the desktop application, unlike the engine.
std::unique_ptr<ui::DevicePanel> make_multiband_panel(ui::DevicePanelHost host);

} // namespace kj::native
