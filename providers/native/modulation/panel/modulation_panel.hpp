#pragma once

#include "inspector/DevicePanel.hpp"

namespace kj::native {

// The dedicated desktop editor of the native modulation effect.
std::unique_ptr<ui::DevicePanel> make_modulation_panel(ui::DevicePanelHost host);

} // namespace kj::native
