#pragma once

#include <juce_core/juce_core.h>
#include <filesystem>

namespace kj::ui {

inline std::filesystem::path file_path(const juce::File& file) {
#ifdef _WIN32
    return std::filesystem::path(file.getFullPathName().toWideCharPointer());
#else
    return std::filesystem::path(file.getFullPathName().toStdString());
#endif
}

inline juce::File juce_path(const std::filesystem::path& path) {
    if (path.empty()) return {};
#ifdef _WIN32
    return juce::File(juce::String(path.c_str()));
#else
    return juce::File(juce::String(path.string()));
#endif
}

} // namespace kj::ui
