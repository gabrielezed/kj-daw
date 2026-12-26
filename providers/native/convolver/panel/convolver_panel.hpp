#pragma once

#include "inspector/DevicePanel.hpp"

namespace kj::native {

// The dedicated desktop editor of the convolver.
std::unique_ptr<ui::DevicePanel> make_convolver_panel(ui::DevicePanelHost host);

} // namespace kj::native
