#pragma once
#include "workspace/Workspace.hpp"

namespace kj::desktop {
inline constexpr ui::ExampleProject examples[]{
    {"Evening Study", "evening-desktop.kj"},
    {"Harbor Signals", "harbor-signals.kj"},
    {"Lantern Crossing", "lantern-crossing.kj", true},
    {"Copper Coast", "copper-coast.kj", false, true},
    {"After Hours", "after-hours.kj", false, true},
    {"Yard Signal", "yard-signal.kj"},
};
}
