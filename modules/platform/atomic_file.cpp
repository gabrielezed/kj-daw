#include <kj/atomic_file.hpp>
#include <kj/foundation.hpp>
#include <kj/project_file.hpp>

#include <random>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace kj {
namespace fs = std::filesystem;
namespace {

void clean(const fs::path& staging, const fs::path& payload) noexcept {
    std::error_code ignored;
    if (!payload.empty()) fs::remove(payload, ignored);
    if (!staging.empty()) fs::remove(staging, ignored);
}

fs::path reserve(const fs::path& parent) {
    std::random_device random;
    for (int attempt = 0; attempt < 16; ++attempt) {
        const auto candidate = parent / (".kj-write-" + std::to_string(random()) +
                                          "-" + std::to_string(random()));
        std::error_code error;
        if (fs::create_directory(candidate, error)) return candidate;
        if (error && error != std::errc::file_exists) {
            throw Error(ErrorCode::io, "Cannot reserve staging directory: " + error.message());
        }
    }
    throw Error(ErrorCode::io, "Cannot reserve unique staging directory");
}

} // namespace

AtomicFile::AtomicFile(const fs::path& target) : target_(fs::absolute(target)) {
    if (target.filename().empty()) throw Error(ErrorCode::io, "Output must name a file");
    reject_managed_output(target_);
    staging_ = reserve(target_.parent_path());
    try {
        payload_ = staging_ / "payload";
        stream_.open(payload_, std::ios::binary | std::ios::trunc);
        if (!stream_) throw Error(ErrorCode::io, "Cannot open staging file");
    } catch (...) {
        if (stream_.is_open()) stream_.close();
        clean(staging_, payload_);
        throw;
    }
}

AtomicFile::~AtomicFile() {
    if (stream_.is_open()) stream_.close();
    clean(staging_, payload_);
}

void AtomicFile::publish() {
    stream_.close();
    if (!stream_) throw Error(ErrorCode::io, "Cannot complete staging write");
#ifdef _WIN32
    if (!MoveFileExW(payload_.c_str(), target_.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const std::error_code error(static_cast<int>(GetLastError()), std::system_category());
        throw Error(ErrorCode::io, "Cannot publish file: " + error.message());
    }
#else
    std::error_code error;
    fs::rename(payload_, target_, error);
    if (error) throw Error(ErrorCode::io, "Cannot publish file: " + error.message());
#endif
}

} // namespace kj
