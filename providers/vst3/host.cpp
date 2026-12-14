#include "internal.hpp"
#include "scan_panel.hpp"

#include <charconv>
#include <cmath>
#include <limits>

namespace kj::vst3 {
namespace {
constexpr std::size_t digest_length = 64;
constexpr std::size_t max_steps_for_labels = 16;
constexpr int unbounded_release_seconds = 5;

std::uint64_t unsigned_le(std::span<const std::uint8_t> bytes) {
    std::uint64_t value = 0;
    for (auto it = bytes.rbegin(); it != bytes.rend(); ++it) value = (value << 8) | *it;
    return value;
}

void validate_preset(std::span<const std::uint8_t> data, std::string_view type) {
    if (data.size() < 56 || std::memcmp(data.data(), "VST3", 4) != 0 ||
        juce::String::fromUTF8(reinterpret_cast<const char*>(data.data() + 8), 32).toLowerCase().toStdString() != type.substr(5))
        throw Error(ErrorCode::format, "VST3 preset header or class identity is invalid");
    const auto table = unsigned_le(data.subspan(40, 8));
    if (table < 48 || table > data.size() - 8 || std::memcmp(data.data() + table, "List", 4) != 0)
        throw Error(ErrorCode::format, "VST3 preset chunk table is invalid");
    const auto count = unsigned_le(data.subspan(table + 4, 4));
    if (!count || count > 32 || data.size() - table - 8 != count * 20)
        throw Error(ErrorCode::format, "VST3 preset chunk count is invalid");
    unsigned components = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto entry = data.subspan(table + 8 + i * 20, 20);
        const auto offset = unsigned_le(entry.subspan(4, 8));
        const auto length = unsigned_le(entry.subspan(12, 8));
        if (offset < 48 || offset > table || length > table - offset)
            throw Error(ErrorCode::format, "VST3 preset chunk is outside the payload");
        if (std::memcmp(entry.data(), "Comp", 4) == 0) ++components;
    }
    if (components != 1) throw Error(ErrorCode::format, "VST3 preset requires exactly one component chunk");
}

std::string parameter_id(juce::AudioProcessorParameter& parameter) {
    const auto* hosted = dynamic_cast<const juce::HostedAudioProcessorParameter*>(&parameter);
    if (!hosted) throw Error(ErrorCode::invalid, "VST3 parameter has no stable ID");
    auto id = "p" + hosted->getParameterID().toStdString();
    if (!valid_device_id(id)) throw Error(ErrorCode::invalid, "Invalid VST3 parameter ID");
    return id;
}

struct Parameter {
    std::string id, label;
    ParameterKind kind{ParameterKind::continuous};
    int steps{};
    ParameterValue initial{};
    std::vector<std::string> labels;
    std::vector<ParameterChoice> choices;

    ParameterValue value(float normalized) const {
        if (kind == ParameterKind::boolean) return normalized >= 0.5f;
        if (kind == ParameterKind::continuous) return static_cast<double>(normalized);
        return static_cast<std::int32_t>(std::lround(static_cast<double>(normalized) * steps));
    }

    float normalize(const ParameterValue& input) const {
        const auto scalar = std::visit([](auto item) { return static_cast<float>(item); }, input);
        return steps > 0 ? scalar / static_cast<float>(steps) : scalar;
    }
};

struct Definition {
    Definition(const ScanEntry& scanned, std::shared_ptr<const LockedBinary> file)
        : scan(scanned), binary(std::move(file)) {}

    ScanEntry scan;
    std::shared_ptr<const LockedBinary> binary;
    DeviceState defaults;
    std::vector<Parameter> metadata;
    std::vector<ParameterDescriptor> descriptors;
    bool editor{};
    std::string publisher, version;

    void describe(juce::AudioPluginInstance& plugin) {
        const auto parameters = plugin.getParameters();
        if (parameters.size() > 4096)
            throw Error(ErrorCode::limit, "This instrument exposes more than 4096 hosted parameters");
        metadata.reserve(std::min(device_max_parameters, static_cast<std::size_t>(parameters.size())));
        for (auto* source : parameters) {
            // The JUCE hosted list also contains MIDI mappings and readonly display controls.
            if (!source->isAutomatable() || source->isMetaParameter()) continue;
            if (metadata.size() == device_max_parameters)
                throw Error(ErrorCode::limit, "This instrument exceeds 64 editable automation parameters");
            auto id = parameter_id(*source);
            auto label = source->getName(64).toStdString();
            if (!valid_name(label)) label = id;
            if (std::ranges::find(metadata, id, &Parameter::id) != metadata.end())
                throw Error(ErrorCode::invalid, "VST3 parameter IDs are duplicated");
            auto& field = metadata.emplace_back();
            field.id = std::move(id);
            field.label = std::move(label);
            if (source->isBoolean()) {
                field.kind = ParameterKind::boolean;
                field.steps = 1;
            } else if (source->isDiscrete()) {
                const auto steps = source->getNumSteps();
                if (steps < 2) throw Error(ErrorCode::invalid, "Invalid VST3 parameter range");
                field.kind = ParameterKind::integer;
                field.steps = steps - 1;
                if (static_cast<std::size_t>(steps) <= max_steps_for_labels) {
                    for (int i = 0; i < steps; ++i)
                        field.labels.push_back(source->getText(float(i) / float(field.steps), 48).toStdString());
                    if (std::ranges::all_of(field.labels, valid_name)) field.kind = ParameterKind::choice;
                }
            }
            const auto initial = source->getDefaultValue();
            if (!std::isfinite(initial)) throw Error(ErrorCode::invalid, "Invalid VST3 parameter default");
            field.initial = field.value(std::clamp(initial, 0.0f, 1.0f));
        }
        for (auto& field : metadata) {
            if (field.kind == ParameterKind::choice)
                for (std::size_t i = 0; i < field.labels.size(); ++i)
                    field.choices.push_back({static_cast<std::int32_t>(i), field.labels[i]});
            descriptors.push_back({field.id, field.label, field.steps ? "" : "normalized", field.kind, 0,
                                   field.steps ? double(field.steps) : 1.0, field.steps ? 1.0 : 0.0,
                                   field.initial, field.choices});
        }
    }

    void validate(const DeviceState& state) const {
        if (state.opaque.size() <= digest_length ||
            !std::equal(binary->digest.begin(), binary->digest.end(), state.opaque.view().begin()))
            throw Error(ErrorCode::conflict, "The project requires a different VST3 binary. Admit the exact original version.");
        validate_preset(state.opaque.view().subspan(digest_length), scan.type);
    }

    DeviceState capture(juce::AudioPluginInstance& plugin, bool include_parameters) const {
        const auto saved = preset(plugin);
        DeviceState state{scan.type, 1};
        const auto bytes = static_cast<const std::uint8_t*>(saved.getData());
        std::vector<std::uint8_t> opaque(binary->digest.begin(), binary->digest.end());
        opaque.insert(opaque.end(), bytes, bytes + saved.getSize());
        state.opaque = std::move(opaque);
        if (include_parameters) {
            for (auto* parameter : plugin.getParameters()) {
                const auto match = std::ranges::find(metadata, parameter_id(*parameter), &Parameter::id);
                if (match != metadata.end()) state.parameters.push_back({match->id, match->value(parameter->getValue())});
            }
            std::ranges::sort(state.parameters, {}, &DeviceParameter::id);
        }
        validate_device_state(state);
        validate(state);
        return state;
    }

    void restore(juce::AudioPluginInstance& plugin, const DeviceState& state) const {
        validate(state);
        const auto data = state.opaque.view().subspan(digest_length);
        if (!plugin.getVST3Client()->setPreset({data.data(), data.size()}))
            throw Error(ErrorCode::format, "The VST3 instrument rejected its saved preset");
        for (auto* parameter : plugin.getParameters()) {
            const auto id = parameter_id(*parameter);
            if (const auto* value = device_value(state, id)) {
                const auto meta = std::ranges::find(metadata, id, &Parameter::id);
                if (meta == metadata.end()) throw Error(ErrorCode::format, "VST3 parameter metadata changed");
                parameter->setValueNotifyingHost(meta->normalize(*value));
            }
        }
    }
};

class Processor final : public RetainedProcessor, private juce::AudioPlayHead {
public:
    Processor(std::shared_ptr<const Definition> owner, const DeviceState& state, ProcessorSetup setup)
        : definition(std::move(owner)), setup(setup), plugin(create(definition->scan.description, setup)),
          audio(2, static_cast<int>(setup.max_block)) {
        plugin->setNonRealtime(setup.offline);
        midi.ensureSize(16 * 1024);
        definition->restore(*plugin, state);
        plugin->setPlayHead(this);
    }

    ~Processor() override { plugin->setPlayHead(nullptr); }

    ProcessorTiming activate() override {
        plugin->prepareToPlay(setup.rate, static_cast<int>(setup.max_block));
        const auto seconds = plugin->getTailLengthSeconds();
        // An explicitly infinite vendor tail has no natural arrangement extent.
        // Admission discloses the render cutoff. Invalid and excessive finite tails still fail.
        const auto tail = seconds == std::numeric_limits<double>::infinity()
            ? static_cast<std::int64_t>(setup.rate) * unbounded_release_seconds
            : std::isfinite(seconds) && seconds >= 0 && seconds <= device_max_tail_seconds
                ? static_cast<std::int64_t>(std::ceil(seconds * setup.rate)) : -1;
        return {static_cast<unsigned>(plugin->getLatencySamples()), tail};
    }

    void reset() noexcept override {
        // JUCE's VST3 reset toggles component activation. Use timed note-offs on the audio thread.
        reset_pending = true;
    }

    void process(ProcessorContext time, std::span<const ProcessorEvent> events,
                 std::span<float> left, std::span<float> right) noexcept override {
        context = time;
        midi.clear();
        if (std::exchange(reset_pending, false)) {
            for (std::size_t pitch = 0; pitch < held.size(); ++pitch) {
                if (held[pitch]) midi.addEvent(juce::MidiMessage::noteOff(1, static_cast<int>(pitch)), 0);
            }
            held.fill(0);
        }
        // A MIDI pitch/channel has no portable per-occurrence voice identity.
        // Retrigger the most recent onset and release only after the final paired off.
        for (const auto& event : events) {
            auto& count = held[event.pitch];
            const auto pitch = static_cast<int>(event.pitch);
            const auto offset = static_cast<int>(event.offset);
            if (event.on) {
                if (count++) midi.addEvent(juce::MidiMessage::noteOff(1, pitch), offset);
                midi.addEvent(juce::MidiMessage::noteOn(1, pitch, static_cast<juce::uint8>(event.velocity)), offset);
            } else if (count && !--count) midi.addEvent(juce::MidiMessage::noteOff(1, pitch), offset);
        }
        juce::AudioBuffer<float> block(audio.getArrayOfWritePointers(), 2, static_cast<int>(left.size()));
        block.clear();
        plugin->processBlock(block, midi);
        const auto clean = [](float sample) noexcept {
            return std::isfinite(sample) ? std::clamp(sample, -64.0f, 64.0f) : 0.0f;
        };
        std::transform(block.getReadPointer(0), block.getReadPointer(0) + left.size(), left.begin(), clean);
        std::transform(block.getReadPointer(1), block.getReadPointer(1) + right.size(), right.begin(), clean);
    }

    void deactivate() noexcept override { plugin->releaseResources(); }
    DeviceState capture() const override { return definition->capture(*plugin, true); }

private:
    juce::Optional<PositionInfo> getPosition() const override {
        PositionInfo info;
        info.setIsPlaying(true);
        info.setIsLooping(context.looping);
        info.setTimeInSamples(static_cast<juce::int64>(context.frame));
        info.setTimeInSeconds(double(context.frame) / setup.rate);
        info.setBpm(context.milli_bpm / 1000.0);
        info.setTimeSignature(TimeSignature{static_cast<int>(context.numerator), static_cast<int>(context.denominator)});
        info.setPpqPosition(double(context.tick.value) / ticks_per_quarter);
        return info;
    }

    std::shared_ptr<const Definition> definition;
    ProcessorSetup setup;
    std::unique_ptr<juce::AudioPluginInstance> plugin;
    juce::AudioBuffer<float> audio;
    juce::MidiBuffer midi;
    std::array<unsigned, 128> held{};
    ProcessorContext context{};
    bool reset_pending{};
};

class Editor final : public juce::Component {
public:
    Editor(std::shared_ptr<const Definition> definition, const DeviceState& state, std::function<void(DeviceState)> commit,
           std::function<void()> audition, std::function<void(juce::String)> report)
        : definition(std::move(definition)), plugin(create(this->definition->scan.description, {48'000, 256, 2, false})),
          commit(std::move(commit)), audition(std::move(audition)), report(std::move(report)) {
        this->definition->restore(*plugin, state);
        plugin->prepareToPlay(48'000, 256);
        baseline = read_state();
        view.reset(plugin->createEditorAndMakeActive());
        if (!view) throw Error(ErrorCode::missing, "The VST3 instrument could not open its editor");
        addAndMakeVisible(*view);
        addAndMakeVisible(apply);
        addAndMakeVisible(preview);
        addAndMakeVisible(status);
        apply.onClick = [this] { checkpoint(false); };
        preview.onClick = [this] { checkpoint(true); };
        const auto bounds = view->getLocalBounds();
        setSize(std::max(bounds.getWidth(), 400), std::max(bounds.getHeight(), 100) + 60);
        status.setText("Apply changes to the track before closing the editor.", juce::dontSendNotification);
    }

    void resized() override {
        auto area = getLocalBounds();
        auto footer = area.removeFromBottom(60).reduced(8, 3);
        auto buttons = footer.removeFromTop(25);
        apply.setBounds(buttons.removeFromLeft(100));
        preview.setBounds(buttons.removeFromLeft(125).reduced(3, 0));
        status.setBounds(footer);
        const juce::ScopedValueSetter flag(laying_out, true);
        view->setBounds(area);
    }

    void childBoundsChanged(juce::Component* component) override {
        if (component == view.get() && !laying_out)
            setSize(std::clamp(view->getWidth(), 400, 8192), std::clamp(view->getHeight(), 100, 8100) + 60);
    }

    ~Editor() override {
        view.reset();
        plugin->releaseResources();
    }

    std::optional<DeviceState> pending() {
        auto current = read_state();
        if (current == baseline) return {};
        // A newly captured preset replaces the old baseline. Preserve only fresh
        // controller changes, since cached values may predate a vendor preset.
        std::erase_if(current.parameters, [this](const auto& entry) {
            const auto* old = device_value(baseline, entry.id);
            return old && *old == entry.value;
        });
        return current;
    }
private:
    DeviceState read_state() {
        juce::AudioBuffer<float> scratch(2, 1);
        scratch.clear();
        juce::MidiBuffer midi;
        // Deliver queued controller updates to the editor's independent component.
        plugin->processBlock(scratch, midi);
        return definition->capture(*plugin, true);
    }
    void checkpoint(bool play) {
        try {
            if (auto current = pending()) {
                // Capture the comparison baseline before committing. A capture
                // failure must leave the canonical revision untouched.
                auto accepted = read_state();
                commit(std::move(*current));
                baseline = std::move(accepted);
            }
            status.setText("Track state saved to the current revision.", juce::dontSendNotification);
            if (play) audition();
        } catch (const std::exception& e) {
            status.setText(e.what(), juce::dontSendNotification);
            report(e.what());
        }
    }

    std::shared_ptr<const Definition> definition;
    std::unique_ptr<juce::AudioPluginInstance> plugin;
    std::unique_ptr<juce::AudioProcessorEditor> view;
    std::function<void(DeviceState)> commit;
    std::function<void()> audition;
    std::function<void(juce::String)> report;
    DeviceState baseline;
    bool laying_out{};
    juce::TextButton apply{"Apply to track"}, preview{"Apply and audition"};
    juce::Label status;
};

struct Registration {
    InstrumentProvider provider{};
    std::shared_ptr<const Definition> definition;
};
} // namespace

std::unique_ptr<juce::AudioPluginInstance> create(const juce::PluginDescription& description, ProcessorSetup setup) {
    juce::AudioPluginFormatManager manager;
    manager.addFormat(std::make_unique<juce::VST3PluginFormat>());
    juce::String error;
    auto plugin = manager.createPluginInstance(description, setup.rate, static_cast<int>(setup.max_block), error);
    if (!plugin) throw Error(ErrorCode::missing, "Could not instantiate VST3: " + error.toStdString());
    plugin->releaseResources();
    auto layout = plugin->getBusesLayout();
    for (auto& input : layout.inputBuses) input = juce::AudioChannelSet::disabled();
    for (auto& output : layout.outputBuses) output = juce::AudioChannelSet::disabled();
    if (setup.channels != 2 || layout.outputBuses.isEmpty() || !plugin->acceptsMidi())
        throw Error(ErrorCode::invalid, "VST3 requires a MIDI instrument with a stereo main output");
    layout.outputBuses.getReference(0) = juce::AudioChannelSet::stereo();
    if (!plugin->setBusesLayout(layout) || plugin->getBusesLayout() != layout)
        throw Error(ErrorCode::invalid, "VST3 instrument rejected stereo output with auxiliary buses disabled");
    return plugin;
}

juce::MemoryBlock preset(juce::AudioPluginInstance& plugin) {
    auto state = plugin.getVST3Client()->getPreset();
    if (state.getSize() < 56 || state.getSize() > device_max_opaque - digest_length)
        throw Error(ErrorCode::limit, "The VST3 preset is unavailable or exceeds the checkpoint size limit");
    return state;
}

std::string identity(const juce::MemoryBlock& state) {
    const auto* bytes = static_cast<const char*>(state.getData());
    const auto id = "vst3." + juce::String::fromUTF8(bytes + 8, 32).toLowerCase().toStdString();
    validate_preset({reinterpret_cast<const std::uint8_t*>(bytes), state.getSize()}, id);
    return id;
}

struct Host::Impl {
    Impl(DeviceCatalog& devices, std::function<void(std::string_view)> changed) : devices(devices), changed(std::move(changed)) {}
    DeviceCatalog& devices;
    std::function<void(std::string_view)> changed;
    std::vector<std::shared_ptr<const Registration>> registrations;
    std::unique_ptr<juce::DocumentWindow> scanner;
};

Host::Host(DeviceCatalog& devices, std::function<void(std::string_view)> changed) : impl(std::make_unique<Impl>(devices, std::move(changed))) {}
Host::~Host() = default;

void Host::show_scan() {
    if (!impl->scanner) impl->scanner = std::make_unique<ScanWindow>(*this);
    impl->scanner->setVisible(true);
    impl->scanner->toFront(true);
}

std::string Host::admit(const ScanEntry& entry) {
    const auto binary = std::make_shared<LockedBinary>(juce::File(entry.description.fileOrIdentifier));
    if (entry.fingerprint != binary->digest)
        throw Error(ErrorCode::conflict, "The VST3 binary changed since discovery. Scan it again.");
    auto definition = std::make_shared<Definition>(entry, binary);
    auto plugin = create(entry.description, {48'000, 256, 2, false});
    if (identity(preset(*plugin)) != entry.type)
        throw Error(ErrorCode::conflict, "The instantiated class differs from the class discovered by the scanner");
    definition->describe(*plugin);
    definition->defaults = definition->capture(*plugin, false);
    definition->editor = plugin->hasEditor();
    auto entry_owner = std::make_shared<Registration>();
    entry_owner->definition = definition;
    auto& provider = entry_owner->provider;
    provider.id = definition->scan.type;
    provider.name = definition->scan.description.name.toRawUTF8();
    provider.schema = 1;
    definition->publisher = entry.description.manufacturerName.toStdString();
    definition->version = entry.description.version.toStdString();
    if (valid_name(definition->publisher)) provider.publisher = definition->publisher;
    if (valid_name(definition->version)) provider.version = definition->version;
    provider.fingerprint = binary->digest;
    provider.parameters = definition->descriptors;
    provider.post_note_seconds = device_max_tail_seconds;
    provider.create_processor = [definition](const DeviceState& state, ProcessorSetup setup) {
        return std::make_unique<Processor>(definition, state, setup);
    };
    provider.affinity = {true, true, true, true, true};
    provider.validate = [definition](const DeviceState& state) { definition->validate(state); };
    provider.sparse_parameters = true;
    provider.initial_state = [definition] { return definition->defaults; };
    impl->registrations.reserve(impl->registrations.size() + 1);
    impl->devices.admit(std::shared_ptr<const InstrumentProvider>(entry_owner, &provider));
    impl->registrations.push_back(std::move(entry_owner));
    if (impl->changed) impl->changed(provider.id);
    return entry.type;
}

bool Host::has_editor(const InstrumentProvider* provider) const {
    return std::ranges::any_of(impl->registrations, [&](const auto& entry) {
        return &entry->provider == provider && entry->definition->editor;
    });
}

std::pair<std::unique_ptr<juce::Component>, std::function<std::optional<DeviceState>()>> Host::make_editor(const DeviceState& state, std::function<void(DeviceState)> commit,
                                                  std::function<void()> audition, std::function<void(juce::String)> report) {
    const auto entry = std::ranges::find_if(impl->registrations, [&](const auto& item) { return item->provider.id == state.type; });
    if (entry == impl->registrations.end()) throw Error(ErrorCode::missing, "Original instrument editor is unavailable");
    auto editor = std::make_unique<Editor>((*entry)->definition, state, std::move(commit), std::move(audition), std::move(report));
    const auto pending = [guard = juce::Component::SafePointer<Editor>(editor.get())]() -> std::optional<DeviceState> {
        if (guard) return guard->pending();
        return {};
    };
    return {std::move(editor), pending};
}

} // namespace kj::vst3
