#include <kj/atomic_file.hpp>
#include <kj/foundation.hpp>
#include <kj/project_file.hpp>

#include <random>

namespace kj {
namespace fs = std::filesystem;
namespace {

void clean(const fs::path& staging) noexcept {
    std::error_code ignored;
    if (!staging.empty()) fs::remove_all(staging, ignored);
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

StagedFile::StagedFile(fs::path payload, std::uint64_t expected_bytes)
    : payload_(std::move(payload)), stream_(payload_, std::ios::binary | std::ios::trunc), expected_bytes_(expected_bytes) {
    if (!stream_) throw Error(ErrorCode::io, "Cannot open staging file");
}

void StagedFile::shorten(std::uint64_t bytes) {
    if (sealed_ || bytes > expected_bytes_) throw Error(ErrorCode::io, "Cannot shorten the staged file");
    stream_.close();
    // A writer that announced its longest size may stop earlier.
    if (!stream_ || fs::file_size(payload_) < bytes || fs::file_size(payload_) > expected_bytes_)
        throw Error(ErrorCode::io, "Staged WAV write is incomplete");
    fs::resize_file(payload_, bytes);
    expected_bytes_ = bytes;
}

const fs::path& StagedFile::seal() {
    if (stream_.is_open()) stream_.close();
    if (!stream_ || fs::file_size(payload_) != expected_bytes_)
        throw Error(ErrorCode::io, "Staged WAV write is incomplete");
    flush_project_file(payload_);
    sealed_ = true;
    return payload_;
}

const fs::path& StagedFile::seal_variable() {
    if (stream_.is_open()) stream_.close();
    if (!stream_ || fs::file_size(payload_) == 0)
        throw Error(ErrorCode::io, "Staged audio write is incomplete");
    flush_project_file(payload_);
    sealed_ = true;
    return payload_;
}

AtomicFile::AtomicFile(const OutputDestination& destination, bool replace, std::uint64_t expected_bytes)
    : destination_(destination), lock_(destination_.path().parent_path()) {
    if (destination_.exists() && !replace)
        throw Error(ErrorCode::conflict, "Output exists. Confirm replacement or choose a different name.");
    check_destination();
    const auto parent = destination_.path().parent_path();
    if (fs::space(parent).available < expected_bytes)
        throw Error(ErrorCode::io, "Insufficient free space to stage the complete WAV");
    staging_ = reserve(parent);
    try {
        file_.emplace(staging_ / "payload", expected_bytes);
    } catch (...) {
        clean(staging_);
        throw;
    }
}

AtomicFile::~AtomicFile() {
    file_.reset();
    clean(staging_);
}

void AtomicFile::check_destination() const {
    const auto& target = destination_.path();
    if (project_target(target) != target || publication_stamp(target) != destination_.stamp_)
        throw Error(ErrorCode::conflict, "Output changed since selection. Select the destination again.");
}

void AtomicFile::publish(const std::function<void()>& before_replace) {
    if (!file_->sealed()) throw Error(ErrorCode::io, "Cannot publish an incomplete WAV");
    check_destination();
    const auto& target = destination_.path();
    if (before_replace) before_replace();
    publish_project_file(staging_ / "payload", target, destination_.exists());
    try {
        flush_project_directory(target.parent_path());
    } catch (const std::exception& error) {
        throw Error(ErrorCode::io, std::string("Output was replaced, but directory durability is unconfirmed: ") +
                    error.what());
    }
}

fs::path AtomicFolder::target(const fs::path& path) {
    const auto name = path.filename();
    if (name.empty() || name == "." || name == "..") throw Error(ErrorCode::io, "The destination must name a new folder");
    const auto target = fs::canonical(fs::absolute(path).parent_path()) / name;
    // A name that ends like a project or its storage would be mistaken for one.
    reject_managed_output(target / "file");
    auto extension = target.extension().u8string();
    for (auto& ch : extension)
        if (ch >= u8'A' && ch <= u8'Z') ch = static_cast<char8_t>(ch + (u8'a' - u8'A'));
    if (extension.starts_with(u8".kj")) throw Error(ErrorCode::invalid, "This name is reserved for KJ projects");
    if (fs::symlink_status(target).type() != fs::file_type::not_found)
        throw Error(ErrorCode::conflict, "A file or folder with this name exists. Choose a different name.");
    return target;
}

AtomicFolder::AtomicFolder(const fs::path& path, std::uint64_t expected_bytes)
    : target_(target(path)), lock_(target_.parent_path()) {
    if (fs::space(target_.parent_path()).available < expected_bytes)
        throw Error(ErrorCode::io, "Insufficient free space to stage every file");
    staging_ = reserve(target_.parent_path());
}

AtomicFolder::~AtomicFolder() {
    files_.clear();
    clean(staging_);
}

StagedFile& AtomicFolder::add(const std::string& name, std::uint64_t expected_bytes) {
    const auto path = staging_ / fs::path(std::u8string(name.begin(), name.end()));
    if (path.parent_path() != staging_ || fs::exists(path)) throw Error(ErrorCode::io, "Cannot stage two files with one name");
    return *files_.emplace_back(std::make_unique<StagedFile>(path, expected_bytes));
}

void AtomicFolder::publish(const std::function<void()>& before_publish) {
    for (const auto& file : files_)
        if (!file->sealed()) throw Error(ErrorCode::io, "Cannot publish an incomplete folder");
    flush_project_directory(staging_);
    if (target(target_) != target_) throw Error(ErrorCode::conflict, "The destination changed. Select it again.");
    if (before_publish) before_publish();
    publish_project_folder(staging_, target_);
    try {
        flush_project_directory(target_.parent_path());
    } catch (const std::exception& error) {
        throw Error(ErrorCode::io, std::string("The files were written, but directory durability is unconfirmed: ") + error.what());
    }
}

} // namespace kj
