#include <kj/project_file.hpp>
#include <kj/foundation.hpp>

#include <algorithm>
#include <cerrno>
#include <cstdint>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#include <sys/syscall.h>
#endif
#endif

namespace kj {
namespace fs = std::filesystem;
namespace {

[[noreturn]] void io_failure(const char* operation, int code) {
#ifdef _WIN32
    const auto& category = std::system_category();
#else
    const auto& category = std::generic_category();
#endif
    throw Error(ErrorCode::io, std::string(operation) + ": " + std::error_code(code, category).message());
}

#ifdef _WIN32
struct NativeFile {
    HANDLE value;
    ~NativeFile() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

BY_HANDLE_FILE_INFORMATION file_info(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info)) {
        io_failure("Cannot inspect file identity", static_cast<int>(GetLastError()));
    }
    if (GetFileType(file) != FILE_TYPE_DISK || info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        throw Error(ErrorCode::io, "Publication requires a regular file with one name");
    }
    return info;
}
#else
struct NativeFile {
    int value;
    ~NativeFile() { if (value >= 0) close(value); }
};

struct stat file_info(int file) {
    struct stat info{};
    if (fstat(file, &info) != 0) io_failure("Cannot inspect file identity", errno);
    if (!S_ISREG(info.st_mode) || info.st_nlink != 1) {
        throw Error(ErrorCode::io, "Publication requires a regular file with one name");
    }
    return info;
}
#endif

} // namespace

bool regular_file_exists(const fs::path& path) {
    return publication_stamp(path).has_value();
}

std::optional<PublicationStamp> publication_stamp(const fs::path& path) {
#ifdef _WIN32
    NativeFile file{CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr)};
    if (file.value != INVALID_HANDLE_VALUE) {
        const auto info = file_info(file.value);
        const auto join = [](DWORD high, DWORD low) { return (std::uint64_t{high} << 32) | low; };
        return PublicationStamp{info.dwVolumeSerialNumber, join(info.nFileIndexHigh, info.nFileIndexLow),
            join(info.ftCreationTime.dwHighDateTime, info.ftCreationTime.dwLowDateTime),
            join(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime),
            join(info.nFileSizeHigh, info.nFileSizeLow), 0};
    }
    const auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return {};
    io_failure("Cannot inspect project publication file", static_cast<int>(error));
#else
    struct stat info{};
    if (lstat(path.c_str(), &info) == 0) {
        if (!S_ISREG(info.st_mode) || info.st_nlink != 1)
            throw Error(ErrorCode::io, "Publication requires a regular file with one name");
#ifdef __APPLE__
        const auto changed = info.st_ctimespec;
        const auto modified = info.st_mtimespec;
#else
        const auto changed = info.st_ctim;
        const auto modified = info.st_mtim;
#endif
        return PublicationStamp{static_cast<std::uint64_t>(info.st_dev), static_cast<std::uint64_t>(info.st_ino),
            static_cast<std::uint64_t>(changed.tv_sec), static_cast<std::uint64_t>(changed.tv_nsec),
            static_cast<std::uint64_t>(modified.tv_sec), static_cast<std::uint64_t>(modified.tv_nsec)};
    }
    if (errno == ENOENT) return {};
    io_failure("Cannot inspect project publication file", errno);
#endif
}

void reject_managed_output(const fs::path& path) {
    auto directory = fs::weakly_canonical(fs::absolute(path).parent_path());
    while (directory != directory.root_path()) {
        auto extension = directory.extension().u8string();
        for (auto& ch : extension)
            if (ch >= u8'A' && ch <= u8'Z') ch = static_cast<char8_t>(ch + (u8'a' - u8'A'));
        if (extension == u8".kj-assets" || extension == u8".kj-recovery")
            throw Error(ErrorCode::io, "Select a destination outside managed project storage");
        directory = directory.parent_path();
    }
}

fs::path project_target(const fs::path& path) {
    auto name = path.filename();
    if (name.empty() || name == "." || name == "..")
        throw Error(ErrorCode::io, "Project destination must name a file");
    auto target = fs::canonical(fs::absolute(path).parent_path()) / name;
    reject_managed_output(target);
#ifdef _WIN32
    const auto& native = name.native();
    if (native.find(L':') != std::wstring::npos || native.back() == L'.' || native.back() == L' ')
        throw Error(ErrorCode::io, "Project destination uses an unsupported Windows file name");
    if (regular_file_exists(target)) {
        std::wstring long_path(32'768, L'\0');
        const auto size = GetLongPathNameW(target.c_str(), long_path.data(), static_cast<DWORD>(long_path.size()));
        if (!size || size >= long_path.size())
            throw Error(ErrorCode::io, "Cannot resolve the project file name");
        long_path.resize(size);
        target = fs::path(std::move(long_path));
    }
#else
    regular_file_exists(target);
#endif
    // Keep recovery namespaces distinct from project destinations.
    auto extension = target.extension().u8string();
    for (auto& ch : extension) {
        if (ch >= u8'A' && ch <= u8'Z') ch = static_cast<char8_t>(ch + (u8'a' - u8'A'));
    }
    if (extension == u8".kj-recovery" || extension == u8".kj-assets")
        throw Error(ErrorCode::io, "This name is reserved for managed project storage");
    return target;
}

void validate_recovery_directory(const fs::path& path) {
#ifdef _WIN32
    const auto attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
#else
    struct stat info{};
    if (lstat(path.c_str(), &info) != 0 || !S_ISDIR(info.st_mode))
#endif
        throw Error(ErrorCode::io, "Project recovery requires a local directory without redirects");
}

std::vector<std::uint8_t> read_local_file(const fs::path& path, std::size_t limit) {
    // Validate before absolute() so platform path normalization cannot hide a redirect component.
    for (const auto& part : path.relative_path()) {
        if (part == "." || part == ".." || part.empty())
            throw Error(ErrorCode::io, "Media path uses an unsupported path component");
#ifdef _WIN32
        const auto& name = part.native();
        if (name.find(L':') != name.npos || name.back() == L'.' || name.back() == L' ')
            throw Error(ErrorCode::io, "Media path uses an unsupported Windows name");
#endif
    }
    const auto full = fs::absolute(path);
#ifdef _WIN32
    if (full.root_name().native().size() != 2 || full.root_name().native()[1] != L':')
        throw Error(ErrorCode::io, "Media must be on a local drive");
    const auto drive = GetDriveTypeW(full.root_path().c_str());
    if (drive == DRIVE_REMOTE || drive == DRIVE_UNKNOWN || drive == DRIVE_NO_ROOT_DIR)
        throw Error(ErrorCode::io, "Media must be on a local drive");
    // Keep parent directories open without delete sharing while reading.
    std::vector<std::unique_ptr<NativeFile>> parents;
    auto directory = full.root_path();
    const auto relative_parent = full.parent_path().relative_path();
    for (const auto& part : relative_parent) {
        directory /= part;
        auto opened = std::make_unique<NativeFile>(INVALID_HANDLE_VALUE);
        opened->value = CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (opened->value == INVALID_HANDLE_VALUE) {
            const auto error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                throw Error(ErrorCode::missing, "Media directory is missing");
            io_failure("Cannot open media directory", static_cast<int>(error));
        }
        FILE_ATTRIBUTE_TAG_INFO info{};
        if (!GetFileInformationByHandleEx(opened->value, FileAttributeTagInfo, &info, sizeof info) ||
            !(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw Error(ErrorCode::io, "Media directory is redirected");
        parents.push_back(std::move(opened));
    }
    NativeFile file{CreateFileW(full.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            throw Error(ErrorCode::missing, "Media file is missing");
        io_failure("Cannot open media file", static_cast<int>(error));
    }
    const auto info = file_info(file.value);
    const auto size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
#else
    NativeFile directory{open(full.root_path().c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY)};
    if (directory.value < 0) io_failure("Cannot open media root", errno);
    const auto relative_parent = full.parent_path().relative_path();
    for (const auto& part : relative_parent) {
        const auto next = openat(directory.value, part.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
        if (next < 0) {
            if (errno == ENOENT) throw Error(ErrorCode::missing, "Media directory is missing");
            io_failure("Cannot open media directory", errno);
        }
        close(directory.value);
        directory.value = next;
    }
    NativeFile file{openat(directory.value, full.filename().c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    if (file.value < 0) {
        if (errno == ENOENT) throw Error(ErrorCode::missing, "Media file is missing");
        io_failure("Cannot open media file", errno);
    }
    const auto size = static_cast<std::uint64_t>(file_info(file.value).st_size);
#endif
    if (size > limit) throw Error(ErrorCode::limit, "Media file exceeds the encoded byte limit");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto chunk = std::min<std::size_t>(bytes.size() - offset, 64 * 1024);
#ifdef _WIN32
        DWORD count{};
        if (!ReadFile(file.value, bytes.data() + offset, static_cast<DWORD>(chunk), &count, nullptr))
            io_failure("Cannot read media file", static_cast<int>(GetLastError()));
#else
        const auto count = read(file.value, bytes.data() + offset, chunk);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) io_failure("Cannot read media file", errno);
#endif
        if (count == 0) throw Error(ErrorCode::format, "Media file ended during import");
        offset += static_cast<std::size_t>(count);
    }
    std::uint8_t extra{};
#ifdef _WIN32
    DWORD count{};
    if (!ReadFile(file.value, &extra, 1, &count, nullptr))
        io_failure("Cannot confirm media file length", static_cast<int>(GetLastError()));
#else
    ssize_t count;
    do { count = read(file.value, &extra, 1); } while (count < 0 && errno == EINTR);
    if (count < 0) io_failure("Cannot confirm media file length", errno);
#endif
    if (count != 0) throw Error(ErrorCode::format, "Media file length changed during import");
    return bytes;
}

void write_new_local_file(const fs::path& path, std::span<const std::uint8_t> bytes) {
#ifdef _WIN32
    NativeFile file{CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE)
        io_failure("Cannot reserve staged audio object", static_cast<int>(GetLastError()));
#else
    NativeFile file{open(path.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_CREAT | O_EXCL, 0600)};
    if (file.value < 0) io_failure("Cannot reserve staged audio object", errno);
#endif
    while (!bytes.empty()) {
        const auto chunk = std::min<std::size_t>(bytes.size(), 64 * 1024);
#ifdef _WIN32
        DWORD count{};
        if (!WriteFile(file.value, bytes.data(), static_cast<DWORD>(chunk), &count, nullptr))
            io_failure("Cannot write staged audio object", static_cast<int>(GetLastError()));
#else
        const auto count = write(file.value, bytes.data(), chunk);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) io_failure("Cannot write staged audio object", errno);
#endif
        if (count == 0) throw Error(ErrorCode::io, "Incomplete staged audio write");
        bytes = bytes.subspan(static_cast<std::size_t>(count));
    }
}

struct ProjectWriterLock::Impl {
    NativeFile file{
#ifdef _WIN32
        INVALID_HANDLE_VALUE
#else
        -1
#endif
    };
    std::string identity;
};

ProjectWriterLock::ProjectWriterLock(const fs::path& path) : impl_(std::make_unique<Impl>()) {
#ifdef _WIN32
    impl_->file.value = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                  OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (impl_->file.value == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_SHARING_VIOLATION)
            throw Error(ErrorCode::conflict, "Another process has this project open for saving");
        io_failure("Cannot acquire project writer", static_cast<int>(error));
    }
    const auto info = file_info(impl_->file.value);
    if (info.nFileSizeHigh || info.nFileSizeLow)
        throw Error(ErrorCode::io, "Unexpected project writer file contents");
    const auto file_id = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    const auto created = (static_cast<std::uint64_t>(info.ftCreationTime.dwHighDateTime) << 32) |
                          info.ftCreationTime.dwLowDateTime;
    impl_->identity = std::to_string(info.dwVolumeSerialNumber) + ":" + std::to_string(file_id) +
                      ":" + std::to_string(created);
#else
    impl_->file.value = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (impl_->file.value < 0) io_failure("Cannot acquire project writer", errno);
    if (flock(impl_->file.value, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EWOULDBLOCK)
            throw Error(ErrorCode::conflict, "Another process has this project open for saving");
        io_failure("Cannot lock project writer", errno);
    }
    const auto info = file_info(impl_->file.value);
    if (info.st_size) throw Error(ErrorCode::io, "Unexpected project writer file contents");
    impl_->identity = std::to_string(info.st_dev) + ":" + std::to_string(info.st_ino);
#endif
}

ProjectWriterLock::~ProjectWriterLock() = default;
const std::string& ProjectWriterLock::identity() const { return impl_->identity; }

struct PublicationDirectoryLock::Impl {
#ifdef _WIN32
    NativeFile directory{INVALID_HANDLE_VALUE};
    NativeFile mutex{INVALID_HANDLE_VALUE};
    bool acquired{};
    ~Impl() { if (acquired) ReleaseMutex(mutex.value); }
#else
    NativeFile directory{-1};
#endif
};

PublicationDirectoryLock::PublicationDirectoryLock(const fs::path& path) : impl_(std::make_unique<Impl>()) {
#ifdef _WIN32
    impl_->directory.value = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (impl_->directory.value == INVALID_HANDLE_VALUE)
        io_failure("Cannot open export directory", static_cast<int>(GetLastError()));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(impl_->directory.value, &info))
        io_failure("Cannot identify export directory", static_cast<int>(GetLastError()));
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        throw Error(ErrorCode::io, "Export requires a regular destination directory");
    const auto name = L"Local\\KJ-Export-" + std::to_wstring(info.dwVolumeSerialNumber) + L"-" +
        std::to_wstring(info.nFileIndexHigh) + L"-" + std::to_wstring(info.nFileIndexLow);
    const auto mutex = CreateMutexW(nullptr, FALSE, name.c_str());
    if (!mutex) io_failure("Cannot open export publication lock", static_cast<int>(GetLastError()));
    impl_->mutex.value = mutex;
    const auto result = WaitForSingleObject(mutex, 0);
    if (result == WAIT_TIMEOUT) throw Error(ErrorCode::conflict, "Another export is publishing in this directory");
    if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED)
        io_failure("Cannot acquire export publication lock", static_cast<int>(GetLastError()));
    impl_->acquired = true;
#else
    impl_->directory.value = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    if (impl_->directory.value < 0) io_failure("Cannot open export directory", errno);
    if (flock(impl_->directory.value, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EWOULDBLOCK) throw Error(ErrorCode::conflict, "Another export is publishing in this directory");
        io_failure("Cannot acquire export publication lock", errno);
    }
#endif
}

PublicationDirectoryLock::~PublicationDirectoryLock() = default;

void flush_project_file(const fs::path& path) {
#ifdef _WIN32
    NativeFile file{CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_WRITE_THROUGH, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE)
        io_failure("Cannot open file for durability flush", static_cast<int>(GetLastError()));
    file_info(file.value);
    if (!FlushFileBuffers(file.value)) io_failure("Cannot flush project file", static_cast<int>(GetLastError()));
#else
    NativeFile file{open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    if (file.value < 0) io_failure("Cannot open file for durability flush", errno);
    file_info(file.value);
    if (fsync(file.value) != 0) io_failure("Cannot flush project file", errno);
#endif
}

void flush_project_directory(const fs::path& path) {
#ifdef _WIN32
    // Win32 does not provide an unprivileged portable directory fsync operation.
    // Publication uses same-volume moves with WRITE_THROUGH and verifies the result.
    (void)path;
#else
    NativeFile directory{open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY)};
    if (directory.value < 0 || fsync(directory.value) != 0)
        io_failure("Cannot flush project directory", errno);
#endif
}

void publish_project_file(const fs::path& staged, const fs::path& target, bool replace) {
#ifdef _WIN32
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!MoveFileExW(staged.c_str(), target.c_str(), flags))
        io_failure("Cannot publish project file", static_cast<int>(GetLastError()));
#else
#ifdef __linux__
    if (!replace) {
        if (syscall(SYS_renameat2, AT_FDCWD, staged.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0)
            return;
        if (errno == EEXIST) throw Error(ErrorCode::conflict, "Project destination appeared during publication");
        io_failure("Cannot publish project file", errno);
    }
#else
    if (!replace) {
        if (link(staged.c_str(), target.c_str()) != 0) {
            if (errno == EEXIST) throw Error(ErrorCode::conflict, "Destination appeared during publication");
            io_failure("Cannot publish file", errno);
        }
        if (unlink(staged.c_str()) != 0)
            io_failure("Output was published, but the staging name could not be removed", errno);
        return;
    }
#endif
    fs::rename(staged, target);
#endif
}

} // namespace kj
