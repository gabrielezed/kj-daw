#include "device_records.hpp"
#include "storage_files.hpp"

#include <kj/asset_media.hpp>
#include <kj/atomic_file.hpp>
#include <kj/preset_library.hpp>
#include <kj/sample_library.hpp>

#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <memory>
#include <random>
#include <sstream>
#include <tuple>

namespace kj {
namespace fs = std::filesystem;
namespace {

constexpr std::string_view extension = ".kjpreset", seal = "sha256 ";
// Hexadecimal state, its record names and 512 parameters.
constexpr std::size_t max_preset_bytes = 2 * device_max_opaque + 256 * 1024;

struct Stored { PresetInfo info; DeviceState state; };

void check_sounds(std::span<const PresetSound> sounds) {
    if (sounds.size() > device_max_audio_bindings) throw Error(ErrorCode::limit, "The preset holds too many sounds");
    for (auto sound = sounds.begin(); sound != sounds.end(); ++sound)
        if (!valid_device_id(sound->binding) || !valid_preset_id(sound->sound) || !valid_name(sound->name) ||
            std::ranges::find(sounds.begin(), sound, sound->binding, &PresetSound::binding) != sound)
            throw Error(ErrorCode::format, "Invalid preset sound");
}

std::string encode(const Stored& preset) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    // Version 2 adds the sounds. A preset without any stays readable for a KJ that knows only version 1.
    out << "KJ-PRESET " << (preset.info.sounds.empty() ? 1 : 2) << '\n'
        << "preset " << std::quoted(preset.info.name) << ' ' << (preset.info.effect ? "effect" : "instrument") << ' '
        << preset.info.created << ' ' << (preset.info.build.empty() ? "-" : preset.info.build) << '\n'
        << "device " << std::quoted(preset.state.type) << ' ' << preset.state.schema << ' ' << preset.state.parameters.size()
        << ' ' << preset.state.opaque.size() << '\n';
    write_device_body(preset.state, [&](auto write) { write(out); });
    for (const auto& sound : preset.info.sounds)
        out << "sound " << std::quoted(sound.binding) << ' ' << sound.sound << ' ' << std::quoted(sound.name) << '\n';
    auto text = std::move(out).str();
    const auto digest = sha256({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
    return text.append(seal).append(digest).append("\n");
}

Stored decode(std::string_view id, const fs::path& path) {
    const auto bytes = read_local_file(path, max_preset_bytes);
    const auto tail = seal.size() + 65;
    if (bytes.size() <= tail) throw Error(ErrorCode::format, "The preset file is truncated");
    const std::string text(bytes.begin(), bytes.end() - static_cast<std::ptrdiff_t>(tail));
    const std::string end(bytes.end() - static_cast<std::ptrdiff_t>(tail), bytes.end());
    if (end != std::string(seal) + sha256({bytes.data(), text.size()}) + "\n")
        throw Error(ErrorCode::format, "The preset file is damaged");
    std::istringstream stream(text);
    auto header = next(stream);
    if (header.word() != "KJ-PRESET") throw Error(ErrorCode::format, "This file is not a KJ preset");
    const auto version = header.integer<unsigned>();
    if (version != 1 && version != 2) throw Error(ErrorCode::version, "A newer KJ wrote this preset");
    header.end();
    Stored result;
    result.info.id = id;
    auto preset = next(stream);
    if (preset.word() != "preset") throw Error(ErrorCode::format, "Expected preset metadata");
    result.info.name = preset.name();
    const auto kind = preset.word();
    if (kind != "effect" && kind != "instrument") throw Error(ErrorCode::format, "Unknown preset kind");
    result.info.effect = kind == "effect";
    result.info.created = preset.integer<std::int64_t>();
    result.info.build = preset.word();
    if (result.info.build == "-") result.info.build.clear();
    preset.end();
    auto device = next(stream);
    if (device.word() != "device") throw Error(ErrorCode::format, "Expected a preset device");
    std::size_t total{};
    result.state = read_device(device, stream, total);
    device.end();
    const auto more = [&] { return stream.peek() != std::istringstream::traits_type::eof(); };
    while (version == 2 && more()) {
        auto record = next(stream);
        if (record.word() != "sound") throw Error(ErrorCode::format, "Expected a preset sound");
        PresetSound sound;
        sound.binding = record.name();
        sound.sound = record.word();
        sound.name = record.name();
        record.end();
        result.info.sounds.push_back(std::move(sound));
    }
    if (more()) throw Error(ErrorCode::format, "Unexpected preset data");
    check_sounds(result.info.sounds);
    result.info.type = result.state.type;
    result.info.schema = result.state.schema;
    result.info.parameters = result.state.parameters.size();
    result.info.opaque_bytes = result.state.opaque.size();
    return result;
}

void write(const fs::path& path, const Stored& preset, bool replace) {
    const auto text = encode(preset);
    AtomicFile file(OutputDestination(path), replace, text.size());
    file.stream().write(text.data(), static_cast<std::streamsize>(text.size()));
    file.seal();
    file.publish();
}

std::string random_id() {
    std::random_device random;
    std::string id;
    while (id.size() < 64) {
        auto bits = random();
        for (int i = 0; i < 8; ++i, bits >>= 4) id += hex[bits & 15];
    }
    return id;
}

void check_name(const std::string& name) {
    if (!valid_name(name) || name.size() > max_preset_name_bytes)
        throw Error(ErrorCode::invalid, "A preset name has 1 to " + std::to_string(max_preset_name_bytes) + " bytes and no control characters");
}

} // namespace

PresetLibrary::PresetLibrary(fs::path folder) : folder_(std::move(folder)) {}

fs::path PresetLibrary::file(std::string_view id) const {
    if (!valid_preset_id(id)) throw Error(ErrorCode::invalid, "Invalid preset ID");
    if (folder_.empty()) throw Error(ErrorCode::io, "The folder of the user's application data is unknown");
    return folder_ / (std::string(id) + std::string(extension));
}

std::vector<PresetInfo> PresetLibrary::list() const {
    std::vector<PresetInfo> result;
    if (folder_.empty()) return result;
    std::error_code error;
    for (fs::directory_iterator entry(folder_, error), end; !error && entry != end; entry.increment(error)) {
        const auto& path = entry->path();
        if (path.extension() != extension) continue;
        const auto stem = path.stem().u8string(); // string() can throw on Windows for a name that a user chose.
        const std::string id(stem.begin(), stem.end());
        if (!valid_preset_id(id)) continue;
        std::error_code unreadable;
        const auto bytes = fs::file_size(path, unreadable);
        const auto changed = fs::last_write_time(path, unreadable);
        if (unreadable) continue;
        std::scoped_lock guard(lock_);
        auto& known = known_[id];
        if (known.bytes != bytes || known.changed != changed) {
            known = {bytes, changed, {}};
            try { known.info = decode(id, path).info; }
            catch (const Error&) {} // One damaged file must not hide the others.
        }
        if (known.info) result.push_back(*known.info);
    }
    if (error && error != std::errc::no_such_file_or_directory)
        throw Error(ErrorCode::io, "Cannot read the preset library: " + error.message());
    std::ranges::sort(result, {}, [](const PresetInfo& item) { return std::tie(item.type, item.name, item.id); });
    return result;
}

DevicePreset PresetLibrary::find(std::string_view id) const {
    const auto path = file(id);
    std::error_code error;
    if (!fs::exists(path, error)) throw Error(ErrorCode::missing, "The library has no such preset");
    auto stored = decode(id, path);
    return {std::move(stored.info.id), std::move(stored.info.name), stored.info.effect, std::move(stored.state), std::move(stored.info.build),
            std::move(stored.info.sounds)};
}

PresetInfo PresetLibrary::info(std::string_view id) const {
    const auto path = file(id);
    std::error_code error;
    if (!fs::exists(path, error)) throw Error(ErrorCode::missing, "The library has no such preset");
    return decode(id, path).info;
}

void PresetLibrary::require_free_name(const std::string& name, const std::string& type, std::string_view except) const {
    const auto presets = list();
    if (except.empty() && presets.size() >= max_presets) throw Error(ErrorCode::limit, "The preset library is full");
    if (std::ranges::any_of(presets, [&](const PresetInfo& item) { return item.name == name && item.type == type && item.id != except; }))
        throw Error(ErrorCode::conflict, "This device already has a preset with that name");
}

void PresetLibrary::check_new(const std::string& name, const std::string& type) const {
    check_name(name);
    require_free_name(name, type, {});
}

PresetInfo PresetLibrary::save(const std::string& name, bool effect, const DeviceState& state, std::string_view build,
                               std::vector<PresetSound> sounds) {
    check_new(name, state.type);
    check_sounds(sounds);
    if (!build.empty() && !valid_device_id(build)) throw Error(ErrorCode::invalid, "Invalid device build");
    Stored preset{{}, state};
    preset.state.audio_bindings.clear();
    if (preset.state.type.empty() || audio_only(preset.state)) throw Error(ErrorCode::invalid, "There is no device to save");
    validate_device_state(preset.state);
    preset.info = {random_id(), name, state.type, effect, state.schema,
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(),
        state.parameters.size(), state.opaque.size(), std::string(build), std::move(sounds)};
    const auto target = file(preset.info.id);
    std::error_code error;
    fs::create_directories(folder_, error);
    if (error) throw Error(ErrorCode::io, "Cannot create the preset library: " + error.message());
    write(target, preset, false);
    return preset.info;
}

PresetInfo PresetLibrary::rename(std::string_view id, const std::string& name) {
    check_name(name);
    auto preset = find(id);
    auto item = info(id);
    require_free_name(name, item.type, id);
    item.name = name;
    write(file(id), {item, std::move(preset.state)}, true);
    return item;
}

void PresetLibrary::remove(std::string_view id) {
    const auto path = file(id);
    std::error_code error;
    if (!fs::exists(path, error)) throw Error(ErrorCode::missing, "The library has no such preset");
    const auto removed = folder_ / "Removed";
    fs::create_directories(removed, error);
    if (!error) fs::rename(path, removed / path.filename(), error);
    if (error) throw Error(ErrorCode::io, "Cannot remove the preset: " + error.message());
}

PresetInfo save_device_preset(PresetLibrary& presets, SampleLibrary& library, const std::string& name, bool effect,
                              const Project& project, const DeviceState& state, std::string_view build) {
    presets.check_new(name, state.type); // Before a copy of any audio.
    std::vector<PresetSound> sounds;
    for (const auto& binding : state.audio_bindings) {
        const auto* asset = find_asset(project, binding.asset);
        if (!asset) throw Error(ErrorCode::missing, "Audio asset does not exist");
        if (!asset->content)
            throw Error(ErrorCode::missing, "The audio of \"" + asset->name + "\" is not available. Reattach its file, then save the preset");
        library.add(*asset->content, asset->name);
        sounds.push_back({binding.id, asset->metadata.digest, asset->name});
    }
    return presets.save(name, effect, state, build, std::move(sounds));
}

const InstrumentProvider& preset_file_provider(const DeviceCatalog& devices, std::string_view type) {
    const auto* provider = devices.find(type);
    if (!provider) provider = devices.processor_effect(type);
    if (!provider) throw Error(ErrorCode::missing, "This device is not loaded: " + std::string(type));
    if (!provider->preset_files) throw Error(ErrorCode::invalid, std::string(provider->name) + " has no preset files of its own");
    return *provider;
}

LocalMediaFile open_preset_file(const InstrumentProvider& provider, const fs::path& path, bool require_absolute) {
    const auto& files = *provider.preset_files;
    auto suffix = path.extension().u8string();
    std::ranges::transform(suffix, suffix.begin(), [](char8_t c) { return c >= u8'A' && c <= u8'Z' ? static_cast<char8_t>(c + 32) : c; });
    if (!std::ranges::equal(suffix, files.extension, {}, [](char8_t c) { return static_cast<char>(c); }))
        throw Error(ErrorCode::format, "Choose a " + std::string(files.extension) + " file");
    auto file = LocalMediaFile::open(path, files.max_bytes, require_absolute);
    if (!file.size()) throw Error(ErrorCode::format, "The preset file is empty");
    files.check(file.peek(DevicePresetFiles::header_bytes));
    return file;
}

DeviceState read_preset_file(const InstrumentProvider& provider, const LocalMediaFile& file) {
    auto state = provider.preset_files->read(file.read_all());
    if (state.type != provider.id) throw Error(ErrorCode::conflict, "The preset file belongs to another device");
    validate_device_state(state);
    return state;
}

std::vector<std::uint8_t> encode_preset_file(const InstrumentProvider& provider, const DevicePreset& preset) {
    if (preset.state.type != provider.id) throw Error(ErrorCode::conflict, "The preset belongs to another device");
    return provider.preset_files->write(provider.adopt ? provider.adopt(preset.state) : preset.state);
}

void write_preset_file(const fs::path& path, std::span<const std::uint8_t> bytes, bool replace) {
    const OutputDestination destination(path);
    if (destination.exists() && !replace) throw Error(ErrorCode::conflict, "A file with this name already exists");
    AtomicFile file(destination, replace, bytes.size());
    file.stream().write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    file.seal();
    file.publish();
}

fs::path user_folder(const char* name, const char* folder, bool local) {
#ifdef _WIN32
    const auto variable = [](const char* key) -> fs::path {
        const std::wstring wide(key, key + std::string_view(key).size());
        wchar_t* value{};
        std::size_t size{};
        if (_wdupenv_s(&value, &size, wide.c_str()) != 0 || !value) return {};
        const std::unique_ptr<wchar_t, decltype(&std::free)> owner(value, &std::free);
        return fs::path(value);
    };
    if (auto chosen = variable(name); !chosen.empty()) return chosen;
    const auto base = variable(local ? "LOCALAPPDATA" : "APPDATA");
#else
    const auto variable = [](const char* key) -> fs::path {
        const char* value = std::getenv(key);
        return value ? fs::path(value) : fs::path{};
    };
    if (auto chosen = variable(name); !chosen.empty()) return chosen;
    auto base = variable(local ? "XDG_STATE_HOME" : "XDG_DATA_HOME");
    if (base.empty() && !variable("HOME").empty()) base = variable("HOME") / ".local" / (local ? "state" : "share");
#endif
    return base.empty() ? fs::path{} : base / "KJ" / folder;
}

fs::path default_preset_folder() { return user_folder("KJ_PRESETS", "Presets", false); }

} // namespace kj
