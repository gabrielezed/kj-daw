#include "clap_library.hpp"
#include "../common/editor_channel.hpp"
#include "../common/remote_host.hpp"
#include <algorithm>
#include <cmath>

namespace kj::clap {
namespace {
struct ClapParameter {
    std::string id, label, unit, group;
    ParameterKind kind{ParameterKind::continuous};
    double minimum{}, maximum{}, step{};
    ParameterScale scale{ParameterScale::normalized};
    bool automatable{true};
    ParameterValue initial{};
    std::vector<std::string> labels;
    std::vector<ParameterChoice> choices;
};

struct Definition {
    Definition(const ScanEntry& scanned, std::shared_ptr<const ::kj::hosting::LockedBinary> locked)
        : scan(scanned), binary(std::move(locked)) {}

    ScanEntry scan;
    std::shared_ptr<const ::kj::hosting::LockedBinary> binary;
    DeviceState defaults;
    std::vector<ClapParameter> metadata;
    std::vector<ParameterDescriptor> descriptors;
    bool editor{};
    std::string publisher, version;

    void describe_remote() {
        const auto result = ::kj::hosting::describe_remote(target_of(scan));
        defaults = ::kj::hosting::read_preset(result->defaults, scan.type, 1);
        validate(defaults);
        editor = result->editor != 0;
        metadata.reserve(result->count);
        for (unsigned i = 0; i < result->count; ++i) {
            const auto& field = result->fields[i];
            ClapParameter param;
            param.id = std::string(::kj::hosting::read_text(field.id));
            param.label = std::string(::kj::hosting::read_text(field.label));
            param.unit = std::string(::kj::hosting::read_text(field.unit));
            param.group = std::string(::kj::hosting::read_text(field.module));
            if (!valid_device_id(param.id) || !valid_name(param.label) ||
                (!param.unit.empty() && !valid_name(param.unit)) ||
                (!param.group.empty() && !valid_name(param.group)))
                throw Error(ErrorCode::format, "Invalid CLAP plug-in parameter metadata");
            if (field.initial.kind > static_cast<::kj::hosting::U32>(ParameterKind::choice))
                throw Error(ErrorCode::format, "Invalid CLAP parameter kind");
            param.kind = static_cast<ParameterKind>(field.initial.kind);
            param.minimum = field.minimum;
            param.maximum = field.maximum;
            param.step = field.step;
            if (!std::isfinite(param.minimum) || !std::isfinite(param.maximum) || !std::isfinite(param.step) ||
                param.minimum > param.maximum || param.step < 0)
                throw Error(ErrorCode::format, "Invalid CLAP parameter range");
            if (field.scale > static_cast<::kj::hosting::U32>(ParameterScale::quadratic))
                throw Error(ErrorCode::format, "Invalid CLAP parameter scale");
            param.scale = static_cast<ParameterScale>(field.scale);
            param.automatable = (field.flags & ::kj::hosting::field_automatable) != 0;
            param.initial = ::kj::hosting::decode(field.initial);
            if (param.kind == ParameterKind::choice) {
                if (std::floor(param.minimum) != param.minimum || std::floor(param.maximum) != param.maximum ||
                    param.step != 1 || param.maximum - param.minimum >= static_cast<double>(field.choices.size()) ||
                    param.maximum - param.minimum < 0)
                    throw Error(ErrorCode::format, "Invalid CLAP parameter choices");
                const auto count = static_cast<unsigned>(param.maximum - param.minimum) + 1;
                for (unsigned j = 0; j < count; ++j) {
                    const auto label = std::string(::kj::hosting::read_text(field.choices[j]));
                    if (!valid_name(label))
                        throw Error(ErrorCode::format, "Invalid CLAP parameter choice label");
                    param.labels.push_back(label);
                }
            }
            if (std::ranges::find(metadata, param.id, &ClapParameter::id) != metadata.end())
                throw Error(ErrorCode::format, "Duplicate CLAP parameter ID");
            metadata.push_back(std::move(param));
        }
        descriptors.reserve(metadata.size());
        for (auto& param : metadata) {
            if (param.kind == ParameterKind::choice) {
                const auto first = static_cast<std::int32_t>(std::lround(param.minimum));
                param.choices.reserve(param.labels.size());
                for (std::size_t i = 0; i < param.labels.size(); ++i)
                    param.choices.push_back({first + static_cast<std::int32_t>(i), param.labels[i]});
                if (static_cast<double>(first + static_cast<std::int32_t>(param.labels.size()) - 1) != param.maximum)
                    throw Error(ErrorCode::format, "Invalid CLAP choice range");
            }
            ParameterDescriptor descriptor{};
            descriptor.id = param.id;
            descriptor.label = param.label;
            descriptor.unit = param.unit;
            descriptor.kind = param.kind;
            descriptor.minimum = param.minimum;
            descriptor.maximum = param.maximum;
            descriptor.step = param.step;
            descriptor.initial = param.initial;
            descriptor.choices = param.choices;
            descriptor.group = param.group;
            descriptor.scale = param.scale;
            descriptor.automatable = param.automatable;
            validate_parameter(descriptor, param.initial);
            descriptors.push_back(descriptor);
        }
    }

    void validate(const DeviceState& state) const {
        validate_device_state(state);
        if (state.type != scan.type) throw Error(ErrorCode::format, "Invalid CLAP device identity");
        validate_clap_state(state.opaque.view(), binary->digest);
        for (const auto& entry : state.parameters) {
            const auto found = std::ranges::find(metadata, entry.id, &ClapParameter::id);
            if (found == metadata.end()) throw Error(ErrorCode::invalid, "Unknown CLAP parameter override");
            validate_parameter(descriptors[static_cast<std::size_t>(found - metadata.begin())], entry.value);
        }
    }

    DeviceState adopt(const DeviceState& state) const {
        validate_device_state(state);
        if (state.type != scan.type) throw Error(ErrorCode::invalid, "The preset belongs to another device type");
        if (state.opaque.size() <= digest_length)
            throw Error(ErrorCode::format, "The preset holds no CLAP state");
        std::vector<std::uint8_t> opaque(binary->digest.begin(), binary->digest.end());
        const auto content = state.opaque.view().subspan(digest_length);
        opaque.insert(opaque.end(), content.begin(), content.end());
        auto adopted = state;
        adopted.opaque = std::move(opaque);
        validate(adopted);
        return adopted;
    }
};

struct Registration {
    InstrumentProvider provider{};
    std::shared_ptr<const Definition> definition;
};

std::shared_ptr<const Registration> describe(const ScanEntry& entry) {
    const auto target = target_of(entry);
    const auto binary = ::kj::hosting::pin_binary(target);
    if (entry.fingerprint != binary->digest)
        throw Error(ErrorCode::conflict, "The CLAP binary changed since discovery. Scan it again.");
    auto definition = std::make_shared<Definition>(entry, binary);
    definition->describe_remote();
    auto registration = std::make_shared<Registration>();
    registration->definition = definition;
    auto& provider = registration->provider;
    provider.id = definition->scan.type;
    provider.name = definition->scan.name;
    provider.schema = 1;
    definition->publisher = definition->scan.publisher;
    definition->version = definition->scan.version;
    if (valid_name(definition->publisher)) provider.publisher = definition->publisher;
    if (valid_name(definition->version)) provider.version = definition->version;
    provider.fingerprint = binary->digest;
    provider.format = "CLAP";
    provider.parameters = definition->descriptors;
    provider.post_note_seconds = device_max_tail_seconds;
    provider.validate = [definition](const DeviceState& state) { definition->validate(state); };
    provider.adopt = [definition](const DeviceState& state) { return definition->adopt(state); };
    provider.create_processor = [definition, validate = provider.validate](const DeviceState& state, ProcessorSetup setup) {
        return ::kj::hosting::remote_processor(target_of(definition->scan), state, setup, definition->descriptors, validate);
    };
    provider.create_inspector = [definition, validate = provider.validate](const DeviceState& state) {
        return ::kj::hosting::remote_inspector(target_of(definition->scan), state, definition->descriptors, validate);
    };
    provider.affinity.clear = true;
    provider.isolated_processing = true;
    provider.keeps_notes = true;
    provider.timed_parameters = true;
    provider.sparse_parameters = true;
    provider.initial_state = [definition] { return definition->defaults; };
    return registration;
}
} // namespace

struct Host::Impl {
    Impl(DeviceCatalog& catalog, std::function<void(std::string_view)> on_changed, juce::File storage,
         juce::Array<juce::File> installed)
        : devices(catalog), changed(std::move(on_changed)), settings(std::move(storage)), standard(std::move(installed)) {}
    DeviceCatalog& devices;
    std::function<void(std::string_view)> changed;
    juce::File settings;
    juce::Array<juce::File> standard;
    std::vector<std::shared_ptr<const Registration>> registrations;
    std::unique_ptr<Library> library;
    bool loaded(const std::string& type) const {
        return std::ranges::any_of(registrations, [&](const auto& entry) { return entry->provider.id == type; });
    }
    void publish(std::shared_ptr<const Registration> entry) {
        const auto& provider = entry->provider;
        registrations.reserve(registrations.size() + 1);
        const std::shared_ptr<const InstrumentProvider> shared(entry, &provider);
        if (entry->definition->scan.instrument) devices.admit(shared);
        else devices.admit_effect(shared);
        registrations.push_back(std::move(entry));
        if (changed) changed(provider.id);
    }
};

Host::Host(DeviceCatalog& devices, std::function<void(std::string_view)> changed, bool local_reference,
           juce::File storage, juce::Array<juce::File> installed)
    : impl(std::make_unique<Impl>(devices, std::move(changed), std::move(storage), std::move(installed))) {
    (void)local_reference;
}
Host::~Host() = default;

void Host::start_library(std::function<void(juce::String, bool)> status, std::function<void()> offers_changed) {
    if (impl->library) return;
    impl->library = std::make_unique<Library>(std::move(status), std::move(offers_changed), impl->settings, impl->standard);
    impl->library->refresh(false);
}
void Host::rescan() { if (impl->library) impl->library->refresh(true); }
std::vector<SearchedFolder> Host::folders() const {
    return impl->library ? impl->library->folders() : std::vector<SearchedFolder>{};
}
void Host::add_folder(const juce::File& folder) { if (impl->library) impl->library->add_folder(folder); }
void Host::change_folder(const juce::String& path, const juce::File& to) {
    if (impl->library) impl->library->change_folder(path, to);
}
void Host::remove_folder(const juce::String& path) { if (impl->library) impl->library->remove_folder(path); }
juce::String Host::progress() const { return impl->library ? impl->library->scan_progress() : juce::String(); }
juce::String Host::report() const {
    return impl->library ? impl->library->report() : juce::String("Plug-in scanning has not started.");
}
std::vector<ScanEntry> Host::offers() const {
    return impl->library ? impl->library->offers() : std::vector<ScanEntry>{};
}
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
int Host::finish_library() { return impl->library ? impl->library->finish() : 0; }
#endif

void Host::prepare(const std::string& type) {
    const auto load = begin(type);
    if (!load.work) return;
    load.work();
    load.finish();
}

Host::Load Host::begin(const std::string& type) {
    if (impl->loaded(type)) return {};
    const auto offered = offers();
    const auto entry = std::ranges::find(offered, type, &ScanEntry::type);
    if (entry == offered.end()) throw Error(ErrorCode::missing, "This plug-in was not found by the last scan");
    struct Attempt {
        ScanEntry entry;
        std::shared_ptr<const Registration> result;
        std::string error;
    };
    const auto attempt = std::make_shared<Attempt>(Attempt{*entry, {}, {}});
    return {[attempt] {
                try { attempt->result = describe(attempt->entry); }
                catch (const std::exception& error) { attempt->error = error.what(); }
            },
            [this, attempt] {
                if (impl->loaded(attempt->entry.type)) return;
                const auto& name = attempt->entry.name;
                try {
                    if (!attempt->result) throw Error(ErrorCode::invalid, attempt->error.empty() ? "Loading was cancelled" : attempt->error);
                    impl->publish(attempt->result);
                } catch (const std::exception& error) {
                    if (impl->library) impl->library->failed_to_load(juce::String::fromUTF8(name.c_str()), juce::String::fromUTF8(error.what()));
                    throw Error(ErrorCode::invalid, name + ": " + error.what());
                }
            }};
}

std::string Host::admit(const ScanEntry& entry) {
    impl->publish(describe(entry));
    return entry.type;
}

bool Host::has_editor(const InstrumentProvider* provider) const {
    return std::ranges::any_of(impl->registrations, [&](const auto& entry) {
        return &entry->provider == provider && entry->definition->editor;
    });
}

EditorSession Host::open_editor(const DeviceState& state, void* main_window,
    std::function<void(DeviceState, std::optional<DeviceParameter>)> commit,
    std::function<void()> audition, std::function<void(juce::String)> report) {
    const auto entry = std::ranges::find_if(impl->registrations, [&](const auto& item) { return item->provider.id == state.type; });
    if (entry == impl->registrations.end() || !(*entry)->definition->editor)
        throw Error(ErrorCode::missing, "Original plug-in editor is unavailable");
    const auto definition = (*entry)->definition;
    return ::kj::hosting::presentation::open(target_of(definition->scan), state, static_cast<HWND>(main_window),
        [definition](const DeviceState& next, const std::optional<DeviceParameter>& edit) {
            definition->validate(next);
            if (edit) {
                const auto field = std::ranges::find(definition->metadata, edit->id, &ClapParameter::id);
                ::kj::hosting::presentation::require_frame(field != definition->metadata.end() &&
                                                           field->kind == ParameterKind::continuous);
            }
        }, std::move(commit), std::move(audition), std::move(report));
}
} // namespace kj::clap
