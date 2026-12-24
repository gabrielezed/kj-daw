#pragma once

#include "inspector/DevicePanel.hpp"

namespace kj::native {

// The dedicated desktop editor of the distortion.
std::unique_ptr<ui::DevicePanel> make_distortion_panel(ui::DevicePanelHost host);

} // namespace kj::native
