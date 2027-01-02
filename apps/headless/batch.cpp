#include "batch.hpp"

#include <kj/asset_media.hpp>
#include <kj/atomic_file.hpp>
#include <kj/child_process.hpp>
#include <kj/devices.hpp>
#include <kj/foundation.hpp>
#include <kj/media_services.hpp>
#include <kj/project.hpp>
#include <kj/queries.hpp>
#include <kj/render.hpp>
#include <kj/script_project.hpp>
#include <kj/session.hpp>
#include <kj/value.hpp>
#include <kj/wave_export.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace {

namespace fs = std::filesystem;
using namespace kj;

constexpr std::size_t max_batch_assets = 1024;
constexpr std::size_t max_description_bytes = 1024 * 1024;
constexpr unsigned max_batch_jobs = 64;

fs::path path_from_utf8(std::string_view value) {
    return fs::path(std::u8string(value.begin(), value.end()));
}

std::string utf8_text(const std::u8string& text) {
    return {text.begin(), text.end()};
}

std::string generic_path(const fs::path& value) {
    return utf8_text(value.lexically_normal().generic_u8string());
}

std::string normalized_key(const fs::path& value) {
    std::error_code error;
    auto absolute = fs::absolute(value, error);
    if (error) absolute = value;
    auto key = generic_path(absolute);
    for (auto& character : key)
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
    return key;
}

bool is_reserved_project_path(const std::string& text) {
    const auto path = path_from_utf8(text);
    auto extension = utf8_text(path.extension().u8string());
    for (auto& character : extension)
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
    return extension == ".kj";
}

std::string sha256_text(std::string_view text) {
    const auto* data = reinterpret_cast<const std::uint8_t*>(text.data());
    return sha256(std::span<const std::uint8_t>(data, text.size()));
}

struct Validation {
    std::vector<std::string> errors;

    void add(const std::string& place, std::string message) {
        errors.push_back((place.empty() ? std::string("$") : place) + ": " + std::move(message));
    }
};

const Value* find_member(const ValueMap& values, std::string_view name) {
    for (const auto& [key, value] : values)
        if (key == name) return &value;
    return nullptr;
}

std::optional<std::int64_t> integer_value(const Value& value) {
    if (const auto* integer = std::get_if<std::int64_t>(&value.data)) return *integer;
    if (const auto* number = std::get_if<std::uint64_t>(&value.data)) {
        if (*number <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            return static_cast<std::int64_t>(*number);
    }
    return std::nullopt;
}

std::optional<double> number_value(const Value& value) {
    if (const auto* integer = std::get_if<std::int64_t>(&value.data)) return static_cast<double>(*integer);
    if (const auto* number = std::get_if<std::uint64_t>(&value.data)) return static_cast<double>(*number);
    if (const auto* number = std::get_if<double>(&value.data)) {
        if (std::isfinite(*number)) return *number;
    }
    return std::nullopt;
}

struct ObjectReader {
    const ValueMap& values;
    std::string place;
    Validation& validation;

    std::string child(std::string_view name) const {
        return place.empty() ? std::string(name) : place + "." + std::string(name);
    }
    const Value* raw(std::string_view name) const { return find_member(values, name); }
    bool present(std::string_view name) const { return raw(name) != nullptr; }

    void unknown(std::initializer_list<std::string_view> allowed) const {
        for (const auto& entry : values) {
            bool known = false;
            for (const auto& item : allowed)
                if (entry.first == item) {
                    known = true;
                    break;
                }
            if (!known) validation.add(child(entry.first), "unknown field");
        }
    }

    std::optional<std::string> string(std::string_view name, bool required = false) const {
        const auto* value = raw(name);
        if (!value) {
            if (required) validation.add(child(name), "missing required field");
            return std::nullopt;
        }
        if (const auto* text = std::get_if<std::string>(&value->data)) {
            if (!valid_utf8(*text)) {
                validation.add(child(name), "expected UTF-8 text");
                return std::nullopt;
            }
            return *text;
        }
        validation.add(child(name), "expected a string");
        return std::nullopt;
    }

    std::optional<bool> boolean(std::string_view name) const {
        const auto* value = raw(name);
        if (!value) return std::nullopt;
        if (const auto* flag = std::get_if<bool>(&value->data)) return *flag;
        validation.add(child(name), "expected a boolean");
        return std::nullopt;
    }

    std::optional<std::int64_t> integer(std::string_view name, bool required = false) const {
        const auto* value = raw(name);
        if (!value) {
            if (required) validation.add(child(name), "missing required field");
            return std::nullopt;
        }
        if (const auto parsed = integer_value(*value)) return *parsed;
        validation.add(child(name), "expected an integer");
        return std::nullopt;
    }

    std::optional<double> number(std::string_view name) const {
        const auto* value = raw(name);
        if (!value) return std::nullopt;
        if (const auto parsed = number_value(*value)) return *parsed;
        validation.add(child(name), "expected a finite number");
        return std::nullopt;
    }
};

struct AssetSpec {
    std::string name;
    std::string scriptArg;
    fs::path scriptPath;
    std::string scriptSource;
    std::string scriptSha;
    Value args;
    std::int64_t seed{};
    std::string fileName;
    fs::path outputPath;
    unsigned rate{48'000};
    WaveExportOptions options;
    std::optional<TickRange> range;
    std::optional<std::string> section;
};

struct BatchSpec {
    std::string descriptionArg;
    fs::path descriptionPath;
    std::string descriptionSha;
    fs::path outputFolder;
    fs::path manifestPath;
    std::string manifestArg;
    unsigned jobs{1};
    bool overwrite{};
    std::vector<AssetSpec> assets;
};

bool validate_relative_name(const std::string& text, ObjectReader& reader, std::string_view field, fs::path& output) {
    if (text.empty()) {
        reader.validation.add(reader.child(field), "expected a non-empty relative file name");
        return false;
    }
    if (!valid_utf8(text)) {
        reader.validation.add(reader.child(field), "expected UTF-8 text");
        return false;
    }
    const auto path = path_from_utf8(text);
    if (path.is_absolute() || path.has_root_name() || path.has_root_directory()) {
        reader.validation.add(reader.child(field), "must be a relative path inside the output folder");
        return false;
    }
    for (const auto& part : path) {
        const auto piece = utf8_text(part.u8string());
        if (piece.empty() || piece == "." || piece == "..") {
            reader.validation.add(reader.child(field), "must not contain . or .. path parts");
            return false;
        }
    }
    if (path.filename().empty()) {
        reader.validation.add(reader.child(field), "expected a file name");
        return false;
    }
    if (is_reserved_project_path(text)) {
        reader.validation.add(reader.child(field), "is reserved for KJ project documents");
        return false;
    }
    output = path;
    return true;
}

void read_script_asset(AssetSpec& asset, ObjectReader& reader) {
    auto script = reader.string("script", true);
    if (!script) return;
    asset.scriptArg = *script;
    if (script->empty()) {
        reader.validation.add(reader.child("script"), "expected a script file path");
        return;
    }
    try {
        asset.scriptPath = path_from_utf8(*script);
    } catch (const std::exception&) {
        reader.validation.add(reader.child("script"), "expected a valid file path");
        return;
    }
    std::ifstream file(asset.scriptPath, std::ios::binary | std::ios::ate);
    if (!file) {
        reader.validation.add(reader.child("script"), "cannot open script file");
        return;
    }
    const auto finish = file.tellg();
    if (finish < 0) {
        reader.validation.add(reader.child("script"), "cannot read script file");
        return;
    }
    if (static_cast<std::uint64_t>(finish) > script::max_source_bytes) {
        reader.validation.add(reader.child("script"), "script exceeds 64 KiB");
        return;
    }
    asset.scriptSource.resize(static_cast<std::size_t>(finish));
    file.seekg(0, std::ios::beg);
    if (!asset.scriptSource.empty() &&
        !file.read(asset.scriptSource.data(), static_cast<std::streamsize>(asset.scriptSource.size()))) {
        reader.validation.add(reader.child("script"), "cannot read script file");
        asset.scriptSource.clear();
        return;
    }
    if (!valid_utf8(asset.scriptSource)) {
        reader.validation.add(reader.child("script"), "script must be UTF-8 text");
        asset.scriptSource.clear();
        return;
    }
    asset.scriptSha = sha256_text(asset.scriptSource);
}

AssetSpec parse_asset(const Value& item, std::size_t index, Validation& validation, const fs::path& outputFolder) {
    AssetSpec asset;
    asset.options.measure = true;
    const auto place = "assets[" + std::to_string(index) + "]";
    const auto* fields = std::get_if<ValueMap>(&item.data);
    if (!fields) {
        validation.add(place, "expected an object");
        asset.name = "asset-" + std::to_string(index + 1);
        return asset;
    }
    ObjectReader reader{*fields, place, validation};
    reader.unknown({"name", "script", "args", "seed", "fileName", "fileFormat", "format", "rate", "tail",
                    "dither", "silenceDb", "quality", "bitrateKbps", "mono", "loop", "range", "section",
                    "loudness", "peak", "truePeak"});
    const auto error_start = validation.errors.size();

    if (auto fileName = reader.string("fileName", true)) {
        asset.fileName = *fileName;
        fs::path relative;
        if (validate_relative_name(*fileName, reader, "fileName", relative))
            asset.outputPath = (outputFolder / relative).lexically_normal();
    }

    if (reader.present("name")) {
        if (auto name = reader.string("name")) {
            if (!valid_name(*name))
                validation.add(reader.child("name"), "expected a valid name of 1 to 160 visible characters");
            else
                asset.name = *name;
        }
    }

    read_script_asset(asset, reader);

    if (const auto* args = reader.raw("args")) {
        asset.args = *args;
        try {
            const auto text = script::json_text(*args);
            if (text.size() > script::max_json_bytes)
                validation.add(reader.child("args"), "arguments exceed 64 KiB");
        } catch (const std::exception& error) {
            validation.add(reader.child("args"), std::string("arguments are not JSON: ") + error.what());
        }
    }

    if (reader.present("seed")) {
        if (auto seed = reader.integer("seed")) {
            if (*seed < 0 || static_cast<std::uint64_t>(*seed) > max_entity_id)
                validation.add(reader.child("seed"), "expected an integer from 0 to " + std::to_string(max_entity_id));
            else
                asset.seed = *seed;
        }
    }

    if (reader.present("fileFormat")) {
        if (auto format = reader.string("fileFormat")) {
            try {
                asset.options.format = parse_audio_file_format(*format);
            } catch (const Error&) {
                validation.add(reader.child("fileFormat"), "expected wav, flac, ogg or mp3");
            }
        }
    }
    if (reader.present("format")) {
        if (auto format = reader.string("format")) {
            try {
                asset.options.samples = parse_wave_samples(*format);
            } catch (const Error&) {
                validation.add(reader.child("format"), "expected pcm16, pcm24 or float32");
            }
        }
    }
    if (reader.present("rate")) {
        if (auto rate = reader.integer("rate")) {
            if (*rate < static_cast<std::int64_t>(render_min_rate) ||
                *rate > static_cast<std::int64_t>(render_max_rate))
                validation.add(reader.child("rate"), "expected an integer from 8000 to 192000");
            else
                asset.rate = static_cast<unsigned>(*rate);
        }
    }
    if (reader.present("tail")) {
        if (auto tail = reader.string("tail")) {
            try {
                asset.options.tail = parse_wave_tail(*tail);
            } catch (const Error&) {
                validation.add(reader.child("tail"), "expected auto, full, trim or cut");
            }
        }
    }
    if (auto value = reader.boolean("dither")) asset.options.dither = *value;
    if (auto value = reader.boolean("mono")) asset.options.mono = *value;
    if (auto value = reader.boolean("loop")) asset.options.loop = *value;

    bool silence_set = false;
    if (reader.present("silenceDb")) {
        silence_set = true;
        if (auto value = reader.integer("silenceDb")) {
            if (*value < wave_silence_min_db || *value > wave_silence_max_db)
                validation.add(reader.child("silenceDb"), "expected an integer from -96 to -48 dBFS");
            else
                asset.options.silence_db = static_cast<int>(*value);
        }
    }
    if (reader.present("quality")) {
        if (auto value = reader.integer("quality")) {
            if (*value < vorbis_quality_min || *value > vorbis_quality_max)
                validation.add(reader.child("quality"), "expected an integer from 0 to 10");
            else
                asset.options.quality = static_cast<int>(*value);
        }
    }
    if (reader.present("bitrateKbps")) {
        if (auto value = reader.integer("bitrateKbps")) {
            const auto bitrate = static_cast<unsigned>(std::max<std::int64_t>(*value, 0));
            if (*value < 0 || std::ranges::find(mp3_bitrates_kbps, bitrate) == mp3_bitrates_kbps.end())
                validation.add(reader.child("bitrateKbps"), "expected 128, 192, 256 or 320");
            else
                asset.options.bitrate_kbps = bitrate;
        }
    }

    if (const auto* rawRange = reader.raw("range")) {
        if (const auto* list = std::get_if<ValueList>(&rawRange->data); !list || list->size() != 2) {
            validation.add(reader.child("range"), "expected [startTick, endTick]");
        } else {
            const auto start = integer_value((*list)[0]);
            const auto end = integer_value((*list)[1]);
            if (!start || !end) {
                validation.add(reader.child("range"), "expected two integer ticks");
            } else if (*start < 0 || *end <= *start || *end > max_tick) {
                validation.add(reader.child("range"), "expected 0 <= startTick < endTick <= " + std::to_string(max_tick));
            } else {
                asset.range = TickRange{Tick{*start}, Tick{*end}};
            }
        }
    }
    if (reader.present("section")) {
        if (auto section = reader.string("section")) {
            if (section->empty())
                validation.add(reader.child("section"), "expected a non-empty section name");
            else
                asset.section = *section;
        }
    }
    if (reader.raw("range") && reader.raw("section"))
        validation.add(reader.child("range"), "choose range or section, not both");

    if (reader.present("loudness")) {
        if (auto value = reader.number("loudness")) {
            if (*value < wave_target_min_lufs || *value > wave_target_max_lufs)
                validation.add(reader.child("loudness"), "expected a number from -70 to 0 LUFS");
            else
                asset.options.target_lufs = *value;
        }
    }
    if (reader.present("peak")) {
        if (auto value = reader.number("peak")) {
            if (*value < wave_target_min_db || *value > wave_target_max_db)
                validation.add(reader.child("peak"), "expected a number from -96 to 0 dBFS");
            else
                asset.options.target_peak = *value;
        }
    }
    if (reader.present("truePeak")) {
        if (auto value = reader.number("truePeak")) {
            if (*value < wave_target_min_db || *value > wave_target_max_db)
                validation.add(reader.child("truePeak"), "expected a number from -96 to 0 dBTP");
            else
                asset.options.true_peak_ceiling = *value;
        }
    }
    if (asset.options.target_lufs && asset.options.target_peak)
        validation.add(reader.child("loudness"), "choose loudness or peak, not both");

    const auto format = asset.options.format;
    const auto samples = asset.options.samples;
    if (format == AudioFileFormat::wav) {
        if (asset.options.dither && samples == WaveSamples::float32)
            validation.add(reader.child("dither"), "dither applies to 16-bit and 24-bit WAV and FLAC files only");
        if (asset.options.quality)
            validation.add(reader.child("quality"), "quality applies to OGG Vorbis only (0 to 10)");
        if (asset.options.bitrate_kbps)
            validation.add(reader.child("bitrateKbps"), "bitrate applies to MP3 only (128, 192, 256 or 320)");
    } else if (format == AudioFileFormat::flac) {
        if (samples == WaveSamples::float32)
            validation.add(reader.child("format"), "FLAC supports pcm16 and pcm24 only");
        if (asset.options.quality)
            validation.add(reader.child("quality"), "quality applies to OGG Vorbis only (0 to 10)");
        if (asset.options.bitrate_kbps)
            validation.add(reader.child("bitrateKbps"), "bitrate applies to MP3 only (128, 192, 256 or 320)");
    } else if (format == AudioFileFormat::ogg) {
        if (samples != WaveSamples::pcm16)
            validation.add(reader.child("format"), "OGG Vorbis uses format pcm16; use quality 0 to 10");
        if (asset.options.dither)
            validation.add(reader.child("dither"), "dither applies to 16-bit and 24-bit WAV and FLAC files only");
        if (asset.options.bitrate_kbps)
            validation.add(reader.child("bitrateKbps"), "bitrate applies to MP3 only (128, 192, 256 or 320)");
    } else if (format == AudioFileFormat::mp3) {
        if (samples != WaveSamples::pcm16)
            validation.add(reader.child("format"), "MP3 uses format pcm16; use bitrateKbps 128, 192, 256 or 320");
        if (asset.options.dither)
            validation.add(reader.child("dither"), "dither applies to 16-bit and 24-bit WAV and FLAC files only");
        if (asset.options.quality)
            validation.add(reader.child("quality"), "quality applies to OGG Vorbis only (0 to 10)");
        if (asset.rate != 44'100u && asset.rate != 48'000u)
            validation.add(reader.child("rate"), "MP3 supports 44100 and 48000 Hz only");
    }
    if (silence_set && asset.options.tail != WaveTail::trim)
        validation.add(reader.child("silenceDb"), "requires tail trim");
    if (asset.options.loop) {
        if (format != AudioFileFormat::wav)
            validation.add(reader.child("loop"), "loop export writes WAV files only");
        if (asset.options.tail != WaveTail::automatic && asset.options.tail != WaveTail::cut)
            validation.add(reader.child("tail"), "loop export uses tail auto or cut, not trim or full");
        if (!asset.range && !asset.section)
            validation.add(reader.child("loop"), "requires range or section");
    }
    if (validation.errors.size() == error_start) {
        try {
            validate_wave_options(asset.options, true, asset.rate);
        } catch (const Error& error) {
            validation.add(place, error.what());
        }
    }

    if (asset.name.empty()) {
        std::string candidate;
        if (!asset.fileName.empty())
            candidate = utf8_text(path_from_utf8(asset.fileName).stem().u8string());
        if (!valid_name(candidate)) candidate = "asset-" + std::to_string(index + 1);
        asset.name = std::move(candidate);
    }
    return asset;
}

BatchSpec validate_description(const std::string& text, const std::string& descriptionArg,
                               const fs::path& descriptionPath, std::optional<unsigned> cliJobs, Validation& validation) {
    BatchSpec spec;
    spec.descriptionArg = descriptionArg;
    spec.descriptionPath = descriptionPath;
    spec.descriptionSha = sha256_text(text);
    spec.outputFolder = fs::path(".");
    spec.manifestPath = fs::path("manifest.json");

    Value document;
    try {
        document = read_json(text);
    } catch (const std::exception& error) {
        validation.add("$", error.what());
        return spec;
    }
    const auto* root = std::get_if<ValueMap>(&document.data);
    if (!root) {
        validation.add("$", "expected a JSON object");
        return spec;
    }
    ObjectReader top{*root, "", validation};
    top.unknown({"version", "output", "manifest", "jobs", "assets"});

    if (!top.present("version")) {
        validation.add("version", "missing required field");
    } else if (auto version = top.integer("version")) {
        if (*version != 1) validation.add("version", "expected 1");
    }

    std::string outputText = ".";
    if (top.present("output")) {
        if (auto output = top.string("output")) {
            if (output->empty()) validation.add("output", "expected a non-empty folder path");
            else outputText = *output;
        }
    }
    spec.outputFolder = path_from_utf8(outputText);
    if (top.present("manifest")) {
        if (auto manifest = top.string("manifest")) {
            if (manifest->empty()) validation.add("manifest", "expected a non-empty file path");
            else spec.manifestArg = *manifest;
        }
    } else {
        spec.manifestArg = utf8_text((spec.outputFolder / "manifest.json").generic_u8string());
    }
    if (!spec.manifestArg.empty()) spec.manifestPath = path_from_utf8(spec.manifestArg).lexically_normal();

    if (top.present("jobs")) {
        if (auto jobs = top.integer("jobs")) {
            if (*jobs < 1 || *jobs > static_cast<std::int64_t>(max_batch_jobs))
                validation.add("jobs", "expected an integer from 1 to 64");
            else
                spec.jobs = static_cast<unsigned>(*jobs);
        }
    }
    if (cliJobs) spec.jobs = *cliJobs;

    if (const auto* assetsValue = top.raw("assets")) {
        const auto* list = std::get_if<ValueList>(&assetsValue->data);
        if (!list) {
            validation.add("assets", "expected an array");
        } else {
            if (list->empty()) validation.add("assets", "expected at least one asset");
            if (list->size() > max_batch_assets) validation.add("assets", "at most 1024 assets are allowed");
            const auto count = std::min(list->size(), max_batch_assets);
            for (std::size_t index = 0; index < count; ++index)
                spec.assets.push_back(parse_asset((*list)[index], index, validation, spec.outputFolder));
        }
    } else {
        validation.add("assets", "missing required field");
    }

    if (!is_reserved_project_path(spec.manifestArg) && !spec.manifestArg.empty()) {
        // The manifest may have any name except a KJ project document.
    } else if (!spec.manifestArg.empty()) {
        validation.add("manifest", "is reserved for KJ project documents");
    }

    std::set<std::string> names;
    for (std::size_t index = 0; index < spec.assets.size(); ++index) {
        const auto& asset = spec.assets[index];
        if (!names.insert(asset.name).second)
            validation.add("assets[" + std::to_string(index) + "].name", "duplicate asset name; choose a unique name");
    }

    std::vector<std::pair<std::string, std::string>> reads;
    reads.push_back({normalized_key(spec.descriptionPath), "the description file"});
    for (std::size_t index = 0; index < spec.assets.size(); ++index)
        if (!spec.assets[index].scriptPath.empty())
            reads.push_back({normalized_key(spec.assets[index].scriptPath), "the script of assets[" + std::to_string(index) + "]"});
    struct Write {
        std::string key, place, label;
    };
    std::vector<Write> writes;
    if (!spec.manifestArg.empty()) writes.push_back({normalized_key(spec.manifestPath), "manifest", "the manifest"});
    for (std::size_t index = 0; index < spec.assets.size(); ++index) {
        const auto& asset = spec.assets[index];
        if (!asset.outputPath.empty())
            writes.push_back({normalized_key(asset.outputPath), "assets[" + std::to_string(index) + "].fileName",
                              "assets[" + std::to_string(index) + "].fileName"});
    }
    for (std::size_t index = 0; index < writes.size(); ++index) {
        const auto& write = writes[index];
        for (const auto& read : reads)
            if (write.key == read.first)
                validation.add(write.place, "must be distinct from " + read.second);
        for (std::size_t earlier = 0; earlier < index; ++earlier)
            if (write.key == writes[earlier].key)
                validation.add(write.place, "collides with " + writes[earlier].label);
    }
    return spec;
}

struct BatchError {
    BatchError() = default;
    BatchError(std::string code_, std::string message_, std::string stage_)
        : code(std::move(code_)), message(std::move(message_)), stage(std::move(stage_)) {}
    std::string code, message, stage;
    std::string operation, field, expected, received;
    std::int64_t line{};
};

struct Measures {
    unsigned sample_rate{}, channels{};
    std::uint64_t frames{};
    double duration_seconds{};
    std::optional<double> peak_dbfs, true_peak_dbtp, integrated_lufs;
    std::uint64_t clipped_samples{}, trimmed_frames{}, effect_tail_frames{};
    bool effect_tail_truncated{};
    bool loop{};
    std::uint64_t loop_frames{};
    double loop_boundary_step{}, loop_pass_difference{};
    bool targeted{};
    double gain_db{};
    bool target_capped{};
};

enum class AssetStatus { pending, ok, error, cancelled };

struct AssetOutcome {
    AssetStatus status{AssetStatus::pending};
    std::int64_t seed{};
    std::string sha256;
    std::uint64_t bytes{};
    std::optional<Measures> measures;
    std::vector<std::string> warnings;
    std::optional<BatchError> error;
};

const char* status_name(AssetStatus status) {
    switch (status) {
    case AssetStatus::pending: return "pending";
    case AssetStatus::ok: return "ok";
    case AssetStatus::error: return "error";
    case AssetStatus::cancelled: return "cancelled";
    }
    return "error";
}

BatchError error_from(const Error& error, const std::string& stage) {
    BatchError result;
    result.code = std::string(code_name(error.code));
    result.message = error.what();
    result.stage = stage;
    if (error.fault) {
        result.operation = error.fault->operation;
        result.field = error.fault->field;
        result.expected = error.fault->expected;
        result.received = error.fault->received;
    }
    return result;
}

BatchError error_from(const script::Failure& failure, const std::string& stage) {
    BatchError result;
    result.code = failure.code;
    result.message = failure.message;
    result.stage = stage;
    result.operation = failure.operation;
    result.field = failure.field;
    result.expected = failure.expected;
    result.received = failure.received;
    result.line = failure.line;
    return result;
}

class BatchCancel {
public:
    std::atomic_bool requested{false};
    std::stop_source stop;

    bool register_control(ExportControl& control) {
        const std::lock_guard lock(mutex_);
        if (requested.load(std::memory_order_relaxed)) return false;
        controls_.push_back(&control);
        return true;
    }
    void unregister_control(ExportControl& control) {
        const std::lock_guard lock(mutex_);
        std::erase(controls_, &control);
    }
    void request() {
        if (requested.exchange(true)) return;
        stop.request_stop();
        const std::lock_guard lock(mutex_);
        for (auto* control : controls_) control->cancel();
    }

private:
    std::mutex mutex_;
    std::vector<ExportControl*> controls_;
};

struct ActiveControl {
    BatchCancel& cancel;
    ExportControl& control;
    ~ActiveControl() { cancel.unregister_control(control); }
};

std::atomic_bool batch_interrupted{false};

#ifdef _WIN32
BOOL WINAPI batch_control_handler(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) return FALSE;
    batch_interrupted.store(true, std::memory_order_relaxed);
    return TRUE;
}
#else
void batch_signal_handler(int) { batch_interrupted.store(true, std::memory_order_relaxed); }
#endif

std::jthread watch_batch_interrupt(BatchCancel& cancel) {
    batch_interrupted.store(false, std::memory_order_relaxed);
#ifdef _WIN32
    if (!SetConsoleCtrlHandler(batch_control_handler, TRUE))
        throw Error(ErrorCode::io, "Cannot register batch cancellation");
#else
    if (std::signal(SIGINT, batch_signal_handler) == SIG_ERR)
        throw Error(ErrorCode::io, "Cannot register batch cancellation");
#endif
    return std::jthread([&cancel](std::stop_token stop) {
        while (!stop.stop_requested() && !batch_interrupted.load(std::memory_order_relaxed))
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (batch_interrupted.load(std::memory_order_relaxed)) cancel.request();
    });
}

void run_asset(const BatchSpec& spec, const AssetSpec& asset, const DeviceCatalog& devices,
               const fs::path& scriptProgram, BatchCancel& cancel, std::mutex& exportMutex, AssetOutcome& outcome) {
    outcome.seed = asset.seed;
    std::string stage = "output";
    try {
        if (cancel.requested.load(std::memory_order_relaxed)) return;
        std::error_code ec;
        if (fs::exists(asset.outputPath, ec)) {
            if (ec) throw Error(ErrorCode::io, "Cannot inspect the output file: " + ec.message());
            if (!spec.overwrite) throw Error(ErrorCode::conflict, "Output exists. Confirm replacement or choose a different name.");
        }

        stage = "script";
        Session session(Project{asset.name, 120'000, 1, {}}, devices, application_media_services());
        const auto base = session.snapshot();
        script::Request request;
        request.source = asset.scriptSource;
        request.args = asset.args;
        request.seed = asset.seed;
        const auto report = script::run_on_project(scriptProgram, base, devices, application_media_services(), request,
                                                   {}, cancel.stop.get_token());
        outcome.seed = report.seed;
        if (report.outcome.failure) {
            const auto cancelled = cancel.requested.load(std::memory_order_relaxed) ||
                                   report.outcome.failure->code == "script_cancelled";
            outcome.status = cancelled ? AssetStatus::cancelled : AssetStatus::error;
            outcome.error = error_from(*report.outcome.failure, stage);
            return;
        }
        if (!report.commands.empty())
            (void)session.commit(base.revision, report.commands, {script::max_created, script::max_commands});
        if (cancel.requested.load(std::memory_order_relaxed)) {
            outcome.status = AssetStatus::cancelled;
            outcome.error = BatchError{"cancelled", "Batch cancelled before rendering", "render"};
            return;
        }
        const auto& project = *session.snapshot().project;
        RenderConfig config;
        config.sample_rate = asset.rate;
        config.production_stereo = true;
        stage = "section";
        if (asset.range) config.range = *asset.range;
        else if (asset.section) config.range = section_range(project, *asset.section);

        stage = "output";
        const auto absoluteOutput = fs::absolute(asset.outputPath, ec);
        if (ec) throw Error(ErrorCode::io, "Cannot resolve the output path: " + ec.message());
        const auto parent = absoluteOutput.parent_path();
        if (!parent.empty()) {
            fs::create_directories(parent, ec);
            if (ec && ec != std::errc::file_exists)
                throw Error(ErrorCode::io, "Cannot create the output folder: " + ec.message());
            if (!fs::is_directory(parent, ec) || ec)
                throw Error(ErrorCode::io, "The output folder is not a directory");
        }
        const auto destination = select_wave_destination(absoluteOutput);
        if (destination.exists() && !spec.overwrite)
            throw Error(ErrorCode::conflict, "Output exists. Confirm replacement or choose a different name.");

        stage = "render";
        const std::unique_lock exportLock(exportMutex);
        if (cancel.requested.load(std::memory_order_relaxed)) {
            outcome.status = AssetStatus::cancelled;
            outcome.error = BatchError{"cancelled", "Batch cancelled before rendering", "render"};
            return;
        }
        ExportControl control;
        if (!cancel.register_control(control)) {
            outcome.status = AssetStatus::cancelled;
            outcome.error = BatchError{"cancelled", "Batch cancelled before rendering", "render"};
            return;
        }
        ActiveControl active{cancel, control};
        const auto result = export_wave(project, config, devices, destination, spec.overwrite, control, {}, {}, asset.options);

        stage = "hash";
        std::ifstream input(absoluteOutput, std::ios::binary | std::ios::ate);
        if (!input) throw Error(ErrorCode::io, "Cannot read the rendered file for hashing");
        const auto finish = input.tellg();
        if (finish < 0) throw Error(ErrorCode::io, "Cannot size the rendered file for hashing");
        const auto size = static_cast<std::uint64_t>(finish);
        if (size > static_cast<std::uint64_t>(std::numeric_limits<std::streamsize>::max()))
            throw Error(ErrorCode::limit, "Rendered file is too large to hash");
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        input.seekg(0, std::ios::beg);
        if (!bytes.empty() && !input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
            throw Error(ErrorCode::io, "Cannot read the rendered file for hashing");
        outcome.bytes = size;
        outcome.sha256 = sha256(std::span<const std::uint8_t>(bytes));

        Measures measures;
        measures.sample_rate = result.sample_rate;
        measures.channels = result.channels;
        measures.frames = result.frames;
        measures.duration_seconds = result.sample_rate ? static_cast<double>(result.frames) / result.sample_rate : 0.0;
        const auto peak = std::max(result.left_peak, result.right_peak);
        if (peak > 0.0) measures.peak_dbfs = 20.0 * std::log10(peak);
        measures.true_peak_dbtp = result.true_peak_dbtp;
        measures.integrated_lufs = result.loudness_lufs;
        measures.clipped_samples = result.clipped_samples();
        measures.trimmed_frames = result.trimmed_frames;
        measures.effect_tail_frames = result.effect_tail_frames;
        measures.effect_tail_truncated = result.effect_tail_truncated;
        measures.loop = asset.options.loop;
        measures.loop_frames = result.loop_frames;
        measures.loop_boundary_step = result.loop_boundary_step;
        measures.loop_pass_difference = result.loop_pass_difference;
        measures.targeted = has_wave_level_target(asset.options) || asset.options.true_peak_ceiling.has_value();
        measures.gain_db = result.gain_db;
        measures.target_capped = result.target_capped;
        outcome.measures = std::move(measures);
        outcome.warnings = result.loop_warnings;
        outcome.status = AssetStatus::ok;
        outcome.error.reset();
    } catch (const AudioCancelled&) {
        outcome.status = AssetStatus::cancelled;
        BatchError error;
        error.code = "cancelled";
        error.message = "Cancelled";
        error.stage = stage;
        outcome.error = std::move(error);
    } catch (const Error& error) {
        outcome.status = AssetStatus::error;
        outcome.error = error_from(error, stage);
    } catch (const std::exception& error) {
        outcome.status = AssetStatus::error;
        BatchError failure;
        failure.code = "internal";
        failure.message = error.what();
        failure.stage = stage;
        outcome.error = std::move(failure);
    } catch (...) {
        outcome.status = AssetStatus::error;
        BatchError failure;
        failure.code = "internal";
        failure.message = "Unknown failure";
        failure.stage = stage;
        outcome.error = std::move(failure);
    }
}

const char* bool_json(bool value) { return value ? "true" : "false"; }

void write_double(std::ostream& out, double value) {
    if (!std::isfinite(value)) {
        out << "null";
        return;
    }
    if (value == 0.0) value = 0.0;
    out << value;
}

void write_optional_double(std::ostream& out, const std::optional<double>& value) {
    if (value) write_double(out, *value);
    else out << "null";
}

void write_value_json(std::ostream& out, const Value& value) {
    if (std::holds_alternative<std::monostate>(value.data)) out << "null";
    else if (const auto* flag = std::get_if<bool>(&value.data)) out << bool_json(*flag);
    else if (const auto* integer = std::get_if<std::int64_t>(&value.data)) out << *integer;
    else if (const auto* unsigned_value = std::get_if<std::uint64_t>(&value.data)) out << *unsigned_value;
    else if (const auto* real = std::get_if<double>(&value.data)) write_double(out, *real);
    else if (const auto* text = std::get_if<std::string>(&value.data)) out << json_quote(*text);
    else if (const auto* list = std::get_if<ValueList>(&value.data)) {
        out << '[';
        for (std::size_t index = 0; index < list->size(); ++index) {
            if (index) out << ',';
            write_value_json(out, (*list)[index]);
        }
        out << ']';
    } else if (const auto* map = std::get_if<ValueMap>(&value.data)) {
        out << '{';
        for (std::size_t index = 0; index < map->size(); ++index) {
            if (index) out << ',';
            out << json_quote((*map)[index].first) << ':';
            write_value_json(out, (*map)[index].second);
        }
        out << '}';
    }
}

void write_error_json(std::ostream& out, const BatchError& error) {
    out << "{\"code\":" << json_quote(error.code) << ",\"message\":" << json_quote(error.message)
        << ",\"stage\":" << json_quote(error.stage);
    if (!error.operation.empty()) out << ",\"operation\":" << json_quote(error.operation);
    if (!error.field.empty()) out << ",\"field\":" << json_quote(error.field);
    if (!error.expected.empty()) out << ",\"expected\":" << json_quote(error.expected);
    if (!error.received.empty()) out << ",\"received\":" << json_quote(error.received);
    if (error.line != 0) out << ",\"line\":" << error.line;
    out << '}';
}

std::string manifest_json(const BatchSpec& spec, const std::vector<AssetOutcome>& outcomes, std::string_view status) {
    std::size_t ok = 0, failed = 0, cancelled = 0;
    for (const auto& outcome : outcomes) {
        if (outcome.status == AssetStatus::ok) ++ok;
        else if (outcome.status == AssetStatus::error) ++failed;
        else if (outcome.status == AssetStatus::cancelled) ++cancelled;
    }
    std::ostringstream out;
    out << std::setprecision(15);
    out << "{\"version\":1,\"description\":" << json_quote(spec.descriptionArg)
        << ",\"descriptionSha256\":" << json_quote(spec.descriptionSha)
        << ",\"output\":" << json_quote(generic_path(spec.outputFolder))
        << ",\"manifest\":" << json_quote(generic_path(spec.manifestPath))
        << ",\"status\":" << json_quote(status)
        << ",\"counts\":{\"total\":" << outcomes.size() << ",\"ok\":" << ok << ",\"failed\":" << failed
        << ",\"cancelled\":" << cancelled << "},\"assets\":[";
    for (std::size_t index = 0; index < outcomes.size(); ++index) {
        if (index) out << ',';
        const auto& asset = spec.assets[index];
        const auto& outcome = outcomes[index];
        out << "{\"index\":" << index << ",\"name\":" << json_quote(asset.name)
            << ",\"status\":" << json_quote(status_name(outcome.status))
            << ",\"file\":" << json_quote(generic_path(asset.outputPath))
            << ",\"sha256\":";
        if (outcome.status == AssetStatus::ok) out << json_quote(outcome.sha256);
        else out << "null";
        out << ",\"bytes\":";
        if (outcome.status == AssetStatus::ok) out << outcome.bytes;
        else out << "null";
        out << ",\"inputs\":{\"script\":" << json_quote(asset.scriptArg)
            << ",\"scriptSha256\":" << json_quote(asset.scriptSha) << ",\"args\":";
        write_value_json(out, asset.args);
        out << ",\"seed\":" << outcome.seed << ",\"fileName\":" << json_quote(asset.fileName)
            << ",\"fileFormat\":" << json_quote(audio_file_format_name(asset.options.format))
            << ",\"format\":" << json_quote(wave_samples_name(asset.options.samples))
            << ",\"rate\":" << asset.rate
            << ",\"tail\":" << json_quote(wave_tail_name(asset.options.tail))
            << ",\"dither\":" << bool_json(asset.options.dither)
            << ",\"mono\":" << bool_json(asset.options.mono)
            << ",\"loop\":" << bool_json(asset.options.loop);
        if (asset.range)
            out << ",\"range\":[" << asset.range->start.value << ',' << asset.range->end.value << ']';
        if (asset.section) out << ",\"section\":" << json_quote(*asset.section);
        if (asset.options.target_lufs) out << ",\"loudness\":" << *asset.options.target_lufs;
        if (asset.options.target_peak) out << ",\"peak\":" << *asset.options.target_peak;
        if (const auto ceiling = effective_true_peak_ceiling(asset.options)) out << ",\"truePeak\":" << *ceiling;
        if (asset.options.format == AudioFileFormat::ogg)
            out << ",\"quality\":" << asset.options.quality.value_or(vorbis_quality_default);
        if (asset.options.format == AudioFileFormat::mp3)
            out << ",\"bitrateKbps\":" << asset.options.bitrate_kbps.value_or(mp3_bitrate_default_kbps);
        if (asset.options.tail == WaveTail::trim) out << ",\"silenceDb\":" << asset.options.silence_db;
        out << "},\"measures\":";
        if (outcome.status == AssetStatus::ok && outcome.measures) {
            const auto& measures = *outcome.measures;
            out << "{\"sampleRate\":" << measures.sample_rate << ",\"channels\":" << measures.channels
                << ",\"frames\":" << measures.frames << ",\"durationSeconds\":";
            write_double(out, measures.duration_seconds);
            out << ",\"peakDbfs\":";
            write_optional_double(out, measures.peak_dbfs);
            out << ",\"truePeakDbtp\":";
            write_optional_double(out, measures.true_peak_dbtp);
            out << ",\"integratedLufs\":";
            write_optional_double(out, measures.integrated_lufs);
            out << ",\"clippedSamples\":" << measures.clipped_samples
                << ",\"trimmedFrames\":" << measures.trimmed_frames
                << ",\"effectTailFrames\":" << measures.effect_tail_frames
                << ",\"effectTailTruncated\":" << bool_json(measures.effect_tail_truncated);
            if (measures.loop)
                out << ",\"loopFrames\":" << measures.loop_frames << ",\"loopBoundaryStep\":"
                    << measures.loop_boundary_step << ",\"loopPassDifference\":" << measures.loop_pass_difference;
            if (measures.targeted)
                out << ",\"gainDb\":" << measures.gain_db << ",\"targetCapped\":" << bool_json(measures.target_capped);
            out << '}';
        } else {
            out << "null";
        }
        out << ",\"warnings\":[";
        for (std::size_t warning = 0; warning < outcome.warnings.size(); ++warning) {
            if (warning) out << ',';
            out << json_quote(outcome.warnings[warning]);
        }
        out << "],\"error\":";
        if (outcome.error) write_error_json(out, *outcome.error);
        else out << "null";
        out << '}';
    }
    out << "]}\n";
    return out.str();
}

bool is_number_token(std::string_view text, unsigned& value) {
    if (text.empty()) return false;
    unsigned parsed{};
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, parsed);
    if (result.ec != std::errc{} || result.ptr != end || parsed < 1 || parsed > max_batch_jobs) return false;
    value = parsed;
    return true;
}

void write_usage() {
    std::cerr << "Usage: kj-headless batch DESCRIPTION.json [--jobs N] [--overwrite]\n";
}

} // namespace

int batch_command(const std::vector<std::string>& args, const kj::DeviceCatalog& devices) {
#ifdef _WIN32
    (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
    if (args.size() < 2) {
        write_usage();
        return 2;
    }
    bool overwrite{};
    std::optional<unsigned> cliJobs;
    for (std::size_t index = 2; index < args.size(); ++index) {
        if (args[index] == "--overwrite" && !overwrite) {
            overwrite = true;
        } else if (args[index] == "--jobs" && !cliJobs && index + 1 < args.size()) {
            unsigned jobs{};
            if (!is_number_token(args[++index], jobs)) {
                write_usage();
                return 2;
            }
            cliJobs = jobs;
        } else {
            write_usage();
            return 2;
        }
    }

    const auto descriptionArg = args[1];
    const auto descriptionPath = path_from_utf8(descriptionArg);
    std::string text;
    try {
        std::ifstream file(descriptionPath, std::ios::binary | std::ios::ate);
        if (!file) throw Error(ErrorCode::io, "Cannot open batch description");
        const auto finish = file.tellg();
        if (finish < 0) throw Error(ErrorCode::io, "Cannot read batch description");
        if (static_cast<std::uint64_t>(finish) > max_description_bytes)
            throw Error(ErrorCode::limit, "Batch description exceeds 1 MiB");
        text.resize(static_cast<std::size_t>(finish));
        file.seekg(0, std::ios::beg);
        if (!text.empty() && !file.read(text.data(), static_cast<std::streamsize>(text.size())))
            throw Error(ErrorCode::io, "Cannot read batch description");
    } catch (const Error& error) {
        std::cerr << code_name(error.code) << ": " << error.what() << '\n';
        return 1;
    }

    Validation validation;
    if (!valid_utf8(text)) validation.add("$", "description must be UTF-8 text");
    BatchSpec spec;
    if (validation.errors.empty()) spec = validate_description(text, descriptionArg, descriptionPath, cliJobs, validation);
    if (!validation.errors.empty()) {
        for (const auto& error : validation.errors)
            std::cerr << "invalid: " << descriptionArg << ": " << error << '\n';
        return 1;
    }
    spec.overwrite = overwrite;

    try {
        std::error_code ec;
        if (fs::exists(spec.manifestPath, ec)) {
            if (ec) throw Error(ErrorCode::io, "Cannot inspect the manifest path: " + ec.message());
            if (fs::is_directory(spec.manifestPath, ec))
                throw Error(ErrorCode::io, "The manifest path is a directory");
            if (!overwrite) throw Error(ErrorCode::conflict, "Manifest exists. Use --overwrite or choose another manifest path.");
        }
        if (fs::exists(spec.outputFolder, ec) && !fs::is_directory(spec.outputFolder, ec))
            throw Error(ErrorCode::io, "The output folder is not a directory");
        const auto manifestParent = fs::absolute(spec.manifestPath, ec).parent_path();
        if (!ec && !manifestParent.empty() && fs::exists(manifestParent, ec) && !fs::is_directory(manifestParent, ec))
            throw Error(ErrorCode::io, "The manifest folder is not a directory");
    } catch (const Error& error) {
        std::cerr << code_name(error.code) << ": " << error.what() << '\n';
        return 1;
    }

    BatchCancel cancel;
    std::mutex exportMutex;
    std::jthread watcher = watch_batch_interrupt(cancel);
    std::vector<AssetOutcome> outcomes(spec.assets.size());
    const auto scriptProgram = program_beside("kj-script");
    std::atomic<std::size_t> next{0};
    const auto worker = [&] {
        while (!cancel.requested.load(std::memory_order_relaxed)) {
            const auto index = next.fetch_add(1);
            if (index >= spec.assets.size()) break;
            run_asset(spec, spec.assets[index], devices, scriptProgram, cancel, exportMutex, outcomes[index]);
        }
    };
    if (spec.jobs <= 1) {
        worker();
    } else {
        std::vector<std::jthread> threads;
        threads.reserve(spec.jobs);
        for (unsigned index = 0; index < spec.jobs; ++index) threads.emplace_back(worker);
    }
    watcher.request_stop();
    watcher.join();

    for (auto& outcome : outcomes) {
        if (outcome.status != AssetStatus::pending) continue;
        if (cancel.requested.load()) {
            outcome.status = AssetStatus::cancelled;
            BatchError error;
            error.code = "cancelled";
            error.message = "Batch cancelled before this asset started";
            error.stage = "cancelled";
            outcome.error = std::move(error);
        } else {
            outcome.status = AssetStatus::error;
            BatchError error;
            error.code = "internal";
            error.message = "Asset did not run";
            error.stage = "internal";
            outcome.error = std::move(error);
        }
    }

    bool any_failed{}, any_cancelled{};
    for (const auto& outcome : outcomes) {
        any_failed = any_failed || outcome.status == AssetStatus::error;
        any_cancelled = any_cancelled || outcome.status == AssetStatus::cancelled;
    }
    const bool cancelled = cancel.requested.load() || any_cancelled;
    const bool any_ok = std::ranges::any_of(outcomes, [](const AssetOutcome& item) { return item.status == AssetStatus::ok; });
    const auto status = cancelled ? std::string("cancelled")
                                  : any_failed ? (any_ok ? std::string("partial") : std::string("failed"))
                                               : std::string("ok");
    const auto manifest = manifest_json(spec, outcomes, status);
    try {
        std::error_code ec;
        const auto absoluteManifest = fs::absolute(spec.manifestPath, ec);
        if (ec) throw Error(ErrorCode::io, "Cannot resolve the manifest path: " + ec.message());
        const auto parent = absoluteManifest.parent_path();
        if (!parent.empty()) {
            fs::create_directories(parent, ec);
            if (ec && ec != std::errc::file_exists)
                throw Error(ErrorCode::io, "Cannot create the manifest folder: " + ec.message());
        }
        OutputDestination destination(absoluteManifest);
        AtomicFile file(destination, overwrite, manifest.size());
        file.stream().write(manifest.data(), static_cast<std::streamsize>(manifest.size()));
        if (!file.stream()) throw Error(ErrorCode::io, "Cannot write the manifest");
        file.seal();
        file.publish();
    } catch (const Error& error) {
        std::cerr << code_name(error.code) << ": " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "io: " << error.what() << '\n';
        return 1;
    }

    for (std::size_t index = 0; index < outcomes.size(); ++index) {
        if (outcomes[index].status == AssetStatus::ok || !outcomes[index].error) continue;
        const auto& error = *outcomes[index].error;
        std::cerr << "assets[" << index << "] " << spec.assets[index].name << ": " << error.code << ": "
                  << error.message << '\n';
    }
    std::cout.write(manifest.data(), static_cast<std::streamsize>(manifest.size()));
    if (!std::cout) {
        std::cerr << "io: Output write failed\n";
        return 1;
    }
    if (cancelled) return 130;
    return any_failed ? 1 : 0;
}
