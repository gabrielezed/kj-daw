#pragma once

#include "internal.hpp"
#include <functional>
#include <optional>

namespace kj::vst3 {
namespace {
constexpr std::size_t max_folder_modules = 1024;
constexpr unsigned max_visited_paths = 65536;
constexpr unsigned max_folder_depth = 16;
constexpr int max_custom_folders = 32;

// A bounded XML file written by KJ. Null when it is missing, oversized, damaged or of another kind.
std::unique_ptr<juce::XmlElement> read_xml(const juce::File& file, juce::int64 limit, int max_elements, const char* tag) {
    const auto bytes = file.getSize();
    if (bytes <= 0 || bytes > limit) return {};
    const auto data = file.loadFileAsString();
    if (data.contains("<!") || data.contains("<?")) return {};
    // The parser accepts a document cut in the middle.
    if (const auto end = data.trimEnd(); !end.endsWith("</" + juce::String(tag) + ">") && !end.endsWith("/>")) return {};
    const auto characters = data.toRawUTF8();
    if (std::count(characters, characters + data.getNumBytesAsUTF8(), '<') > max_elements) return {};
    auto document = juce::parseXML(data);
    if (!document || !document->hasTagName(tag)) return {};
    return document;
}

// The musician's own folders, kept apart from the scan cache. The format leaves room for other plug-in formats.
std::optional<juce::StringArray> read_folder_list(const juce::File& file) {
    const auto document = read_xml(file, 256 * 1024, 1024, "kj-plugin-folders");
    if (!document) return std::nullopt;
    juce::StringArray result;
    for (const auto* row : document->getChildWithTagNameIterator("folder")) {
        const auto path = row->getStringAttribute("path");
        if (row->getStringAttribute("format") == "VST3" && juce::File::isAbsolutePath(path)) result.addIfNotAlreadyThere(path);
    }
    return result;
}

bool write_folder_list(const juce::File& file, const juce::StringArray& folders) {
    juce::XmlElement data("kj-plugin-folders");
    for (const auto& folder : folders) {
        auto* row = data.createNewChildElement("folder");
        row->setAttribute("format", "VST3");
        row->setAttribute("path", folder);
    }
    return !file.getParentDirectory().createDirectory().failed() &&
           file.replaceWithText(data.toString(juce::XmlElement::TextFormat().withoutHeader()));
}

struct FolderSearch {
    SearchedFolder::State state{SearchedFolder::State::found};
    juce::String problem;
    std::vector<juce::File> modules;
};

// Finds the modules of one folder. A folder that is missing or over a limit says so and stops only itself.
FolderSearch search_folder(const juce::File& root, const std::function<void()>& check) {
    FolderSearch result;
    const auto incomplete = [&](const char* problem) {
        result.state = SearchedFolder::State::incomplete;
        if (result.problem.isEmpty()) result.problem = problem;
    };
    const auto attributes = [](const juce::File& path) { return GetFileAttributesW(path.getFullPathName().toWideCharPointer()); };
    const auto kind = attributes(root);
    if (kind == INVALID_FILE_ATTRIBUTES) {
        result.state = SearchedFolder::State::missing;
        result.problem = "Not found. It may be renamed, moved or on a disconnected drive";
        return result;
    }
    if (kind & FILE_ATTRIBUTE_REPARSE_POINT) {
        incomplete("This is a link to another folder. Choose the folder it points to");
        return result;
    }
    unsigned visited = 0;
    // Returns false when the whole folder must stop.
    const auto walk = [&](const auto& self, const juce::File& path, unsigned depth) -> bool {
        check();
        if (++visited > max_visited_paths) {
            incomplete("Only partly searched: over 65,536 files. Choose a smaller folder");
            return false;
        }
        const auto flags = attributes(path);
        if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
        if (path.hasFileExtension("vst3")) {
            if (result.modules.size() == max_folder_modules) {
                incomplete("Only partly searched: over 1,024 VST3 modules");
                return false;
            }
            result.modules.push_back(path);
        } else if (flags & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth == max_folder_depth) {
                incomplete("Only partly searched: folders deeper than 16 levels were skipped");
                return true;
            }
            for (const auto& child : juce::RangedDirectoryIterator(path, false, "*", juce::File::findFilesAndDirectories,
                                                                   juce::File::FollowSymlinks::no))
                if (!self(self, child.getFile(), depth + 1)) return false;
        }
        return true;
    };
    walk(walk, root, 0);
    return result;
}
}
} // namespace kj::vst3
