#pragma once

#include "host.hpp"
#include <windows.h>
#include <juce_cryptography/juce_cryptography.h>

namespace kj::vst3 {

struct Handle {
    explicit Handle(HANDLE value = nullptr) : value(value) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE value;
};

inline juce::File binary_file(const juce::File& bundle) {
    if (!bundle.hasFileExtension("vst3"))
        throw Error(ErrorCode::invalid, "Select a VST3 module or bundle");
    return bundle.isDirectory() ? bundle.getChildFile("Contents/x86_64-win")
        .getChildFile(bundle.getFileName()) : bundle;
}

struct LockedBinary {
    explicit LockedBinary(const juce::File& bundle)
        : file(binary_file(bundle)), handle(CreateFileW(file.getFullPathName().toWideCharPointer(), GENERIC_READ,
              FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr)) {
        LARGE_INTEGER size{};
        if (handle.value == INVALID_HANDLE_VALUE || !GetFileSizeEx(handle.value, &size) ||
            size.QuadPart <= 0 || size.QuadPart > 512LL * 1024 * 1024)
            throw Error(ErrorCode::io, "Cannot read the VST3 x64 binary or it exceeds 512 MiB");
        const auto stream = file.createInputStream();
        if (!stream) throw Error(ErrorCode::io, "Cannot fingerprint the VST3 binary");
        digest = juce::SHA256(*stream).toHexString().toStdString();
        if (stream->getPosition() != size.QuadPart) throw Error(ErrorCode::io, "Incomplete VST3 fingerprint");
    }
    juce::File file;
    Handle handle;
    std::string digest;
};

std::unique_ptr<juce::AudioPluginInstance> create(const juce::PluginDescription&, ProcessorSetup);
juce::MemoryBlock preset(juce::AudioPluginInstance&);
std::string identity(const juce::MemoryBlock&);

} // namespace kj::vst3
