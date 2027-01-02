#pragma once

#include "inspector/DevicePanel.hpp"

namespace kj::native {

// The dedicated desktop editor of the extended delay.
std::unique_ptr<ui::DevicePanel> make_delay_panel(ui::DevicePanelHost host);

} // namespace kj::native
