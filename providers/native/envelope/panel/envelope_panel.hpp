#pragma once

#include "inspector/DevicePanel.hpp"

namespace kj::native {

// The dedicated desktop editor of the Envelope.
std::unique_ptr<ui::DevicePanel> make_envelope_panel(ui::DevicePanelHost host);

} // namespace kj::native
