#include <kj/output_name.hpp>
#include <kj/foundation.hpp>

#include <algorithm>
#include <array>

namespace kj {
namespace fs = std::filesystem;
namespace {

char upper(char ch) { return ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 'a' + 'A') : ch; }

std::string upper(std::string_view text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), [](char ch) { return upper(ch); });
    return result;
}

// Windows resolves these to devices with any extension.
bool device_name(std::string_view name) {
    auto stem = upper(name.substr(0, name.find('.')));
    while (stem.ends_with(' ')) stem.pop_back();
    constexpr std::array names{"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"};
    if (std::ranges::find(names, stem) != names.end()) return true;
    if (!stem.starts_with("COM") && !stem.starts_with("LPT")) return false;
    const auto port = std::string_view(stem).substr(3);
    return (port.size() == 1 && port[0] >= '0' && port[0] <= '9') ||
           port == "\xC2\xB9" || port == "\xC2\xB2" || port == "\xC2\xB3";
}

bool taken(const fs::path& path) {
    std::error_code error;
    const auto status = fs::symlink_status(path, error);
    if (status.type() == fs::file_type::not_found) return false;
    if (error) throw Error(ErrorCode::io, "Cannot inspect the destination folder: " + error.message());
    return true;
}

} // namespace

std::string output_file_name(std::string_view proposed, std::string_view extension) {
    const auto reject = [](const char* reason) { throw Error(ErrorCode::invalid, reason); };
    if (!valid_name(proposed) || proposed.size() > max_output_name_bytes)
        reject("A file name needs 1 to 120 UTF-8 bytes without control characters");
    if (proposed.find_first_of("<>:\"/\\|?*") != std::string_view::npos)
        reject("Propose a file name, not a path: < > : \" / \\ | ? * are not allowed");
    if (proposed.front() == ' ' || proposed.front() == '.' || proposed.back() == ' ' || proposed.back() == '.')
        reject("A file name cannot start or end with a space or a dot");
    std::string name(proposed);
    if (name.size() <= extension.size() || upper(std::string_view(name).substr(name.size() - extension.size())) != upper(extension))
        name += extension;
    if (device_name(name)) reject("This file name is reserved by the operating system");
    return name;
}

namespace {
fs::path first_free(const fs::path& folder, const std::string& stem, const std::string& extension, const char* taken_message) {
    for (int index = 1; index < 1000; ++index) {
        const auto name = index == 1 ? stem + extension : stem + ' ' + std::to_string(index) + extension;
        const auto path = folder / fs::path(std::u8string(name.begin(), name.end()));
        const auto companion = [&](const char* suffix) {
            auto sibling = path;
            sibling += suffix;
            return taken(sibling);
        };
        if (!taken(path) && !companion(".kj-assets") && !companion(".kj-history") && !companion(".kj-recovery")) return path;
    }
    throw Error(ErrorCode::conflict, taken_message);
}
} // namespace

fs::path available_output(const fs::path& folder, const std::string& file_name) {
    const auto dot = file_name.rfind('.');
    return first_free(folder, file_name.substr(0, dot), file_name.substr(dot), "Too many files with this name. Propose a different name");
}

fs::path available_folder(const fs::path& parent, const std::string& name) {
    return first_free(parent, name, {}, "Too many folders with this name. Propose a different name");
}

void create_new_folder(const fs::path& folder) {
    std::error_code error;
    fs::create_directories(folder.parent_path(), error);
    if (!error && fs::create_directory(folder, error)) return;
    if (error && error != std::errc::file_exists) throw Error(ErrorCode::io, "Cannot create the project folder: " + error.message());
    throw Error(ErrorCode::conflict, "A file or folder took the name of the new project folder");
}

bool holds_project(const fs::path& folder) {
    std::error_code error;
    for (fs::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error)) {
        const auto extension = entry->path().extension().u8string();
        if (upper({reinterpret_cast<const char*>(extension.data()), extension.size()}) == ".KJ") return true;
    }
    return static_cast<bool>(error);
}

std::string file_name_part(std::string_view text, std::size_t max_bytes) {
    std::string part;
    for (const char ch : text)
        part += static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f || std::string_view("<>:\"/\\|?*").find(ch) != std::string_view::npos ? '-' : ch;
    if (part.size() > max_bytes) {
        while (max_bytes && (static_cast<unsigned char>(part[max_bytes]) & 0xc0) == 0x80) --max_bytes;
        part.resize(max_bytes);
    }
    const auto edge = [](char ch) { return ch == ' ' || ch == '.'; };
    while (!part.empty() && edge(part.back())) part.pop_back();
    const auto first = std::ranges::find_if_not(part, edge);
    return {first, part.end()};
}

} // namespace kj
