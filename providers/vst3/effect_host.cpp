#include "editor_channel.hpp"

namespace kj::vst3 {
namespace {
struct Owner {
    DeviceCatalog catalog;
    std::unique_ptr<Host> host;
};

std::shared_ptr<::kj::hosting::LocalPlugin> load(const ::kj::hosting::Start& s, const juce::File& path,
                                                 const ::kj::hosting::LockedBinary& binary) {
    using namespace ::kj::hosting;
    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> descriptions;
    format.findAllTypesForFile(descriptions, path.getFullPathName());
    check(descriptions.size() <= 32, "Too many plug-in classes");
    const juce::PluginDescription* match{};
    for (const auto* candidate : descriptions) {
        if (candidate->uniqueId != s.uid || candidate->isInstrument != (s.instrument != 0)) continue;
        check(!match, "Ambiguous plug-in class");
        match = candidate;
    }
    check(match, "Plug-in class unavailable");
    auto description = *match;
    description.fileOrIdentifier = path.getFullPathName();
    auto owner = std::make_shared<Owner>();
    owner->host = std::make_unique<Host>(owner->catalog, std::function<void(std::string_view)>{}, true);
    const auto id = owner->host->admit({description, "vst3." + std::string(s.class_id.begin(), s.class_id.end()), binary.digest});
    const auto* provider = s.instrument ? owner->catalog.find(id) : owner->catalog.processor_effect(id);
    check(provider != nullptr, "missing provider");
    auto plugin = std::make_shared<LocalPlugin>();
    plugin->type = id;
    plugin->name = description.name.toStdString();
    plugin->editor = owner->host->has_editor(provider);
    plugin->owner = owner;
    plugin->parameters.assign(provider->parameters.begin(), provider->parameters.end());
    plugin->defaults = provider->initial_state ? provider->initial_state() : DeviceState{id, 1};
    plugin->effective = [owner, instrument = s.instrument != 0](const DeviceState& state) {
        return instrument ? owner->catalog.effective(state) : owner->catalog.effective_effect(state);
    };
    plugin->validate = provider->validate;
    plugin->create_processor = provider->create_processor;
    plugin->create_inspector = provider->create_inspector;
    const auto name = plugin->name;
    plugin->run_window = [owner, name](const Start& start, const DeviceState& state, Shared& shared,
            HANDLE mapping, HANDLE request, HANDLE reply) {
        return ::kj::vst3::isolation::presentation::run_window(
            *owner->host, juce::String::fromUTF8(name.c_str()), state, start, shared, mapping, request, reply);
    };
    plugin->probe_editor = [owner](const DeviceState& state) {
        auto editor = owner->host->make_editor(state, [](DeviceState, auto) {}, [] {}, [](auto) {});
        return editor.first != nullptr;
    };
    return plugin;
}
} // namespace

int processor_child(const juce::StringArray& args) noexcept {
    return ::kj::hosting::run_child_process(args,
        [](const juce::File& path) { return binary_file(path); },
        [](const ::kj::hosting::Start& s, const juce::File& path, const ::kj::hosting::LockedBinary& binary) {
            return load(s, path, binary);
        });
}
} // namespace kj::vst3
