#pragma once

#include "inspector/DevicePanel.hpp"

namespace kj::native {

// The dedicated desktop editor of the equalizer.
std::unique_ptr<ui::DevicePanel> make_equalizer_panel(ui::DevicePanelHost host);

} // namespace kj::native
