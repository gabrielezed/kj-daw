#pragma once

#include <kj/foundation.hpp>
#include <juce_cryptography/juce_cryptography.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef small
#undef small
#endif
#ifdef read
#undef read
#endif
#ifdef open
#undef open
#endif
#ifdef write
#undef write
#endif
#ifdef close
#undef close
#endif

namespace kj::hosting {

struct Handle {
    explicit Handle(HANDLE value = nullptr) : value(value) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE value;
};

// Opens the x64 module read-only without allowing writes or deletes through its ordinary path,
// checks its size and records the SHA-256 used as restoration provenance.
struct LockedBinary {
    explicit LockedBinary(const juce::File& binary)
        : file(binary), handle(CreateFileW(file.getFullPathName().toWideCharPointer(), GENERIC_READ,
              FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr)) {
        LARGE_INTEGER size{};
        if (handle.value == INVALID_HANDLE_VALUE || !GetFileSizeEx(handle.value, &size) ||
            size.QuadPart <= 0 || size.QuadPart > 512LL * 1024 * 1024)
            throw Error(ErrorCode::io, "Cannot read the x64 plug-in binary or it exceeds 512 MiB");
        const auto stream = file.createInputStream();
        if (!stream) throw Error(ErrorCode::io, "Cannot fingerprint the plug-in binary");
        digest = juce::SHA256(*stream).toHexString().toStdString();
        if (stream->getPosition() != size.QuadPart) throw Error(ErrorCode::io, "Incomplete plug-in fingerprint");
    }
    juce::File file;
    Handle handle;
    std::string digest;
};
} // namespace kj::hosting
