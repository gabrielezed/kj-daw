#pragma once

#include "inspector/DevicePanel.hpp"

namespace kj::native {

// The dedicated desktop editor of the compressor.
std::unique_ptr<ui::DevicePanel> make_compressor_panel(ui::DevicePanelHost host);

} // namespace kj::native
