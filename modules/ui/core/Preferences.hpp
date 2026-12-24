#pragma once

#include <juce_data_structures/juce_data_structures.h>

namespace kj::ui {

// Reads of the settings file on this computer. A value that is missing, damaged or out of range gives the
// default and leaves the other values alone.
inline bool stored_flag(const juce::PropertiesFile& store, const char* key, bool fallback) {
    const auto value = store.getValue(key).trim();
    if (value == "1" || value.equalsIgnoreCase("true")) return true;
    if (value == "0" || value.equalsIgnoreCase("false")) return false;
    return fallback;
}

inline int stored_int(const juce::PropertiesFile& store, const char* key, int fallback, int low, int high) {
    const auto value = store.getValue(key).trim();
    if (value.isEmpty() || value.length() > 6 || !value.containsOnly("0123456789")) return fallback;
    const auto number = value.getIntValue();
    return number < low || number > high ? fallback : number;
}

} // namespace kj::ui
