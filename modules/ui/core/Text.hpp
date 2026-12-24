#pragma once

#include <juce_core/juce_core.h>
#include <exception>

namespace kj::ui {

// Core errors are UTF-8 and may quote names or paths. juce::String(const char*) would read every byte as a character.
inline juce::String error_text(const std::exception& error) { return juce::String::fromUTF8(error.what()); }

} // namespace kj::ui
