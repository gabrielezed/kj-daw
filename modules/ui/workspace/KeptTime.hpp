#pragma once

#include <juce_core/juce_core.h>
#include <kj/project.hpp>

namespace kj::ui {

// When the audio of a version was kept, on the clock of this computer.
inline juce::String kept_time(const KeptAudio& kept) {
    return kept.time ? juce::Time(static_cast<juce::int64>(kept.time) * 1000).formatted("%Y-%m-%d %H:%M") : juce::String("Kept audio");
}

} // namespace kj::ui
