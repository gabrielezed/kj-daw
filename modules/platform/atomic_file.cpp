#include <kj/atomic_file.hpp>
#include <kj/foundation.hpp>
#include <kj/project_file.hpp>

#include <random>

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

OutputDestination::OutputDestination(const fs::path& path)
    : path_(project_target(path)), stamp_(publication_stamp(path_)) {}

AtomicFile::AtomicFile(const OutputDestination& destination, bool replace, std::uint64_t expected_bytes)
    : destination_(destination), lock_(destination_.path().parent_path()), expected_bytes_(expected_bytes) {
    if (destination_.exists() && !replace)
        throw Error(ErrorCode::conflict, "Output exists. Confirm replacement or choose a different name.");
    check_destination();
    const auto parent = destination_.path().parent_path();
    if (fs::space(parent).available < expected_bytes_)
        throw Error(ErrorCode::io, "Insufficient free space to stage the complete WAV");
    staging_ = reserve(parent);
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

void AtomicFile::check_destination() const {
    const auto& target = destination_.path();
    if (project_target(target) != target || publication_stamp(target) != destination_.stamp_)
        throw Error(ErrorCode::conflict, "Output changed since selection. Select the destination again.");
}

void AtomicFile::shorten(std::uint64_t bytes) {
    if (sealed_ || bytes > expected_bytes_) throw Error(ErrorCode::io, "Cannot shorten the staged file");
    stream_.close();
    // A writer that announced its longest size may stop earlier.
    if (!stream_ || fs::file_size(payload_) < bytes || fs::file_size(payload_) > expected_bytes_)
        throw Error(ErrorCode::io, "Staged WAV write is incomplete");
    fs::resize_file(payload_, bytes);
    expected_bytes_ = bytes;
}

const fs::path& AtomicFile::seal() {
    if (stream_.is_open()) stream_.close();
    if (!stream_ || fs::file_size(payload_) != expected_bytes_)
        throw Error(ErrorCode::io, "Staged WAV write is incomplete");
    flush_project_file(payload_);
    sealed_ = true;
    return payload_;
}

void AtomicFile::publish(const std::function<void()>& before_replace) {
    if (!sealed_) throw Error(ErrorCode::io, "Cannot publish an incomplete WAV");
    check_destination();
    const auto& target = destination_.path();
    if (before_replace) before_replace();
    publish_project_file(payload_, target, destination_.exists());
    try {
        flush_project_directory(target.parent_path());
    } catch (const std::exception& error) {
        throw Error(ErrorCode::io, std::string("Output was replaced, but directory durability is unconfirmed: ") +
                    error.what());
    }
}

} // namespace kj
