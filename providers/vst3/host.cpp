#include "editor_channel.hpp"
#include "library.hpp"
#include "../common/remote_host.hpp"
#include <kj/display_text.hpp>

#include <charconv>
#include <map>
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

void check_preset_header(std::span<const std::uint8_t> data, std::string_view type) {
    if (data.size() < 56 || std::memcmp(data.data(), "VST3", 4) != 0 ||
        juce::String::fromUTF8(reinterpret_cast<const char*>(data.data() + 8), 32).toLowerCase().toStdString() != type.substr(5))
        throw Error(ErrorCode::format, "VST3 preset header or class identity is invalid");
}

void validate_preset(std::span<const std::uint8_t> data, std::string_view type) {
    check_preset_header(data, type);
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
        if (parameters.size() > 8192)
            throw Error(ErrorCode::limit, "This instrument exposes more than 8192 hosted parameters");
        metadata.reserve(std::min(device_max_descriptors, static_cast<std::size_t>(parameters.size())));
        for (auto* source : parameters) {
            // The JUCE hosted list also contains MIDI mappings and readonly display controls.
            if (!source->isAutomatable() || source->isMetaParameter()) continue;
            if (metadata.size() == device_max_descriptors)
                throw Error(ErrorCode::limit, "This instrument exceeds 2048 editable automation parameters");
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
        descriptors_from_metadata();
    }

    void describe_remote() {
        const auto result = ::kj::hosting::describe_remote(target_of(scan));
        defaults = ::kj::hosting::read_preset(result->defaults, scan.type, 1);
        validate(defaults);
        editor = result->editor != 0;
        metadata.reserve(result->count);
        for (unsigned i = 0; i < result->count; ++i) {
            const auto& item = result->fields[i];
            auto& field = metadata.emplace_back();
            field.id = isolation::read_text(item.id);
            field.label = isolation::read_text(item.label);
            field.initial = isolation::decode(item.initial);
            field.kind = static_cast<ParameterKind>(item.initial.kind);
            if (!valid_device_id(field.id) || !valid_name(field.label) || item.steps >= INT32_MAX ||
                (field.kind == ParameterKind::continuous) != (item.steps == 0) ||
                (field.kind == ParameterKind::boolean && item.steps != 1) ||
                (field.kind == ParameterKind::choice && item.steps >= item.choices.size()))
                throw Error(ErrorCode::format, "Invalid isolated plug-in descriptor");
            field.steps = static_cast<int>(item.steps);
            if (field.kind == ParameterKind::choice) {
                for (unsigned j = 0; j <= item.steps; ++j) {
                    const auto label = isolation::read_text(item.choices[j]);
                    if (!valid_name(label)) throw Error(ErrorCode::format, "Invalid plug-in choice");
                    field.labels.emplace_back(label);
                }
            }
        }
        descriptors_from_metadata();
    }

    void descriptors_from_metadata() {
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

    // The digest names the binary that wrote the state. A preset may come from another version of the same class: the
    // container still has to fit, and the plug-in itself decides whether it restores the content.
    DeviceState adopt(const DeviceState& state) const {
        if (state.opaque.size() <= digest_length) throw Error(ErrorCode::format, "The preset holds no plug-in state");
        std::vector<std::uint8_t> opaque(binary->digest.begin(), binary->digest.end());
        const auto content = state.opaque.view().subspan(digest_length);
        opaque.insert(opaque.end(), content.begin(), content.end());
        auto adopted = state;
        adopted.opaque = std::move(opaque);
        validate(adopted);
        return adopted;
    }

    DeviceState capture(juce::AudioPluginInstance& plugin) const {
        const auto saved = preset(plugin);
        DeviceState state{scan.type, 1};
        const auto bytes = static_cast<const std::uint8_t*>(saved.getData());
        std::vector<std::uint8_t> opaque(binary->digest.begin(), binary->digest.end());
        opaque.insert(opaque.end(), bytes, bytes + saved.getSize());
        state.opaque = std::move(opaque);
        validate_device_state(state);
        validate(state);
        return state;
    }

    void restore(juce::AudioPluginInstance& plugin, const DeviceState& state) const {
        validate(state);
        const auto data = state.opaque.view().subspan(digest_length);
        if (!plugin.getVST3Client()->setPreset({data.data(), data.size()}))
            throw Error(ErrorCode::format, "The VST3 instrument rejected its saved preset");
        apply_overrides(plugin, state);
    }

    void apply_overrides(juce::AudioPluginInstance& plugin, const DeviceState& state) const {
        if (state.parameters.empty()) return;
        std::size_t restored = 0;
        for (auto* parameter : plugin.getParameters()) {
            const auto id = parameter_id(*parameter);
            if (const auto* value = device_value(state, id)) {
                const auto meta = std::ranges::find(metadata, id, &Parameter::id);
                if (meta == metadata.end()) throw Error(ErrorCode::format, "VST3 parameter metadata changed");
                parameter->setValueNotifyingHost(meta->normalize(*value));
                ++restored;
            }
        }
        if (restored != state.parameters.size())
            throw Error(ErrorCode::format, "VST3 parameter unavailable during restoration");
    }
};

class Processor final : public RetainedProcessor, private juce::AudioPlayHead {
public:
    Processor(std::shared_ptr<const Definition> owner, const DeviceState& state, ProcessorSetup setup)
        : definition(std::move(owner)), setup(setup), plugin(create(definition->scan.description, setup)),
          audio(2, static_cast<int>(setup.max_block)), effect(!definition->scan.description.isInstrument) {
        plugin->setNonRealtime(setup.offline);
        midi.ensureSize(16 * 1024);
        definition->restore(*plugin, state);
        // Live edits and AUTO-001 automation, which also drives offline renders, use these controls.
        for (auto* p : plugin->getParameters())
            if (p->isAutomatable() && !p->isMetaParameter()) controls.emplace(parameter_id(*p), p);
        plugin->setPlayHead(this);
    }

    bool deliver(std::string_view id, ParameterValue value) override {
        const auto control = controls.find(id);
        if (control == controls.end()) return false;
        const auto meta = std::ranges::find(definition->metadata, id, &Parameter::id);
        if (meta == definition->metadata.end() || meta->kind != ParameterKind::continuous) return false;
        const auto* scalar = std::get_if<double>(&value);
        if (!scalar || !std::isfinite(*scalar) || *scalar < 0 || *scalar > 1) return false;
        // JUCE's VST3 parameter cache hands this to processBlock. The controller stays on the owner.
        control->second->setValue(meta->normalize(value));
        return plugin->getLatencySamples() == fixed_latency && plugin->getTailLengthSeconds() == fixed_tail &&
               control->second->getValue() == meta->normalize(value);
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
        fixed_tail = seconds;
        fixed_latency = plugin->getLatencySamples();
        return {static_cast<unsigned>(fixed_latency), tail};
    }

    void reset() noexcept override {
        // JUCE's VST3 reset toggles component activation. Use timed note-offs on the audio thread.
        reset_pending = true;
    }

    // Owner thread while the transport holds this processor: JUCE cycles setProcessing and
    // setActive under its process lock, which flushes reverb, delay and look-ahead history.
    void clear() override { plugin->reset(); }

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
            const auto pitch = static_cast<int>(event.pitch);
            const auto offset = static_cast<int>(event.offset);
            if (event.kind != ProcessorEventKind::note) {
                const auto value = static_cast<int>(event.velocity);
                midi.addEvent(event.kind == ProcessorEventKind::pitch_bend ? juce::MidiMessage::pitchWheel(1, value)
                              : event.kind == ProcessorEventKind::pressure ? juce::MidiMessage::channelPressureChange(1, value)
                                                                           : juce::MidiMessage::controllerEvent(1, pitch, value), offset);
                continue;
            }
            auto& count = held[event.pitch];
            if (event.on) {
                if (count++) midi.addEvent(juce::MidiMessage::noteOff(1, pitch), offset);
                midi.addEvent(juce::MidiMessage::noteOn(1, pitch, static_cast<juce::uint8>(event.velocity)), offset);
            } else if (count && !--count) midi.addEvent(juce::MidiMessage::noteOff(1, pitch), offset);
        }
        juce::AudioBuffer<float> block(audio.getArrayOfWritePointers(), 2, static_cast<int>(left.size()));
        if (effect) {
            // Insert effects transform the channel signal in place.
            std::ranges::copy(left, block.getWritePointer(0));
            std::ranges::copy(right, block.getWritePointer(1));
        } else block.clear();
        plugin->processBlock(block, midi);
        const auto clean = [](float sample) noexcept {
            return std::isfinite(sample) ? std::clamp(sample, -64.0f, 64.0f) : 0.0f;
        };
        std::transform(block.getReadPointer(0), block.getReadPointer(0) + left.size(), left.begin(), clean);
        std::transform(block.getReadPointer(1), block.getReadPointer(1) + right.size(), right.begin(), clean);
    }

    // JUCE stores the reported latency in a plain field that restartComponent updates.
    bool timing_changed() const noexcept override { return plugin->getLatencySamples() != fixed_latency; }

    void deactivate() noexcept override { plugin->releaseResources(); }
    DeviceState capture() const override { return definition->capture(*plugin); }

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
    std::map<std::string, juce::AudioProcessorParameter*, std::less<>> controls;
    ProcessorSetup setup;
    std::unique_ptr<juce::AudioPluginInstance> plugin;
    juce::AudioBuffer<float> audio;
    juce::MidiBuffer midi;
    std::array<unsigned, 128> held{};
    ProcessorContext context{};
    double fixed_tail{};
    int fixed_latency{};
    bool reset_pending{};
    bool effect{};
};

// Reads one state in the plug-in's own words. The instance never plays and is not captured.
class Inspector final : public DeviceInspector {
public:
    Inspector(std::shared_ptr<const Definition> owner, const DeviceState& state)
        : definition(std::move(owner)), plugin(create(definition->scan.description, {48'000, 256, 2, true})) {
        plugin->setNonRealtime(true);
        auto saved = state;
        saved.parameters.clear();
        definition->restore(*plugin, saved);
        // setPreset leaves JUCE's copy of the parameter values as it was. Its own state calls read them again from the
        // controller, so values that only the preset holds are right too.
        juce::MemoryBlock current;
        plugin->getStateInformation(current);
        plugin->setStateInformation(current.getData(), static_cast<int>(current.getSize()));
        definition->apply_overrides(*plugin, state);
        plugin->prepareToPlay(48'000, 256);
        juce::AudioBuffer<float> scratch(2, 1);
        scratch.clear();
        juce::MidiBuffer midi;
        plugin->processBlock(scratch, midi);
        for (auto* parameter : plugin->getParameters())
            if (parameter->isAutomatable() && !parameter->isMetaParameter()) controls.emplace(parameter_id(*parameter), parameter);
    }
    ~Inspector() override { plugin->releaseResources(); }

    std::vector<ParameterDisplay> read() override {
        std::vector<ParameterDisplay> values;
        values.reserve(definition->metadata.size());
        for (const auto& field : definition->metadata) {
            auto& control = find(field);
            const auto current = control.getValue();
            if (!std::isfinite(current)) throw Error(ErrorCode::format, "Invalid VST3 parameter value");
            values.push_back({field.value(std::clamp(current, 0.f, 1.f)), text(control, current),
                              text(control, control.getDefaultValue()), printable(control.getLabel())});
        }
        return values;
    }

    ParameterMatch match(std::size_t parameter, std::string_view wanted) override {
        const auto& field = definition->metadata.at(parameter);
        auto& control = find(field);
        const auto found = match_display_text({[&](double at) { return text(control, static_cast<float>(at)); },
            [&](const std::string& value) -> std::optional<double> {
                const double at = control.getValueForText(juce::String::fromUTF8(value.c_str()));
                return std::isfinite(at) ? std::optional(at) : std::nullopt;
            }, printable(control.getLabel()), field.steps}, wanted);
        return {field.value(static_cast<float>(found.position)), found.text};
    }

private:
    juce::AudioProcessorParameter& find(const Parameter& field) const {
        const auto control = controls.find(field.id);
        if (control == controls.end()) throw Error(ErrorCode::format, "VST3 parameter metadata changed");
        return *control->second;
    }
    // At most 40 characters, so that any text fits a protocol field.
    static std::string printable(const juce::String& source) {
        juce::String result;
        for (auto at = source.getCharPointer(); !at.isEmpty();) {
            const auto c = at.getAndAdvance();
            result += c < 0x20 || (c >= 0x7f && c < 0xa0) ? juce::juce_wchar(' ') : c;
        }
        return result.trim().substring(0, 40).toStdString();
    }
    static std::string text(const juce::AudioProcessorParameter& control, float value) {
        return printable(control.getText(value, 64));
    }

    std::shared_ptr<const Definition> definition;
    std::unique_ptr<juce::AudioPluginInstance> plugin;
    std::map<std::string, juce::AudioProcessorParameter*, std::less<>> controls;
};

namespace presentation = isolation::presentation;
class Editor final : public juce::Component, private juce::AudioProcessorListener {
public:
    Editor(std::shared_ptr<const Definition> definition, const DeviceState& state, std::function<void(DeviceState, std::optional<DeviceParameter>)> commit,
           std::function<void()> audition, std::function<void(juce::String)> report, presentation::Bridge* bridge)
        : definition(std::move(definition)), plugin(create(this->definition->scan.description, {48'000, 256, 2, false})),
          commit(std::move(commit)), audition(std::move(audition)), report(std::move(report)), bridge(bridge) {
        this->definition->restore(*plugin, state);
        plugin->prepareToPlay(48'000, 256);
        baseline = presentation::Baseline(read_state());
        edits.restart(!bridge); // Without its own window nobody watches the input.
        if (bridge) {
            bridge->touch = [this] { edits.touch(); };
            bridge->begin = [this](const presentation::Command& command) {
                baseline.settle(command.decision);
                if (command.decision.verdict == static_cast<unsigned>(presentation::Verdict::refuse)) {
                    blocked = true;
                    status.setText("Change refused. Retry Apply or discard the edit.", juce::dontSendNotification);
                } else if (command.decision.verdict) {
                    edits.saved();
                    status.setText("Track state saved to the current revision.", juce::dontSendNotification);
                }
            };
            bridge->pending = [this] {
                return silent || writers.load() || gestures.load() || (this->bridge->capture->reply.proposal.serial
                    ? baseline.newer(changes.load()) : edits.touched() && baseline.dirty(changes.load()));
            };
            bridge->tick = [this] {
                if (requested) {
                    const auto play = std::exchange(requested, 0) == 2;
                    synchronize(true);
                    this->bridge->capture->reply.audition = play;
                } else service([this](std::string_view id, ParameterValue value) {
                    if (id.empty()) this->bridge->capture->reply.cancel = 1;
                    else {
                        send_parameter(id, value);
                        if (!rollback || rollback->id != id) {
                            double previous{};
                            DeviceParameter parameter{std::string(id), value};
                            const bool exact = reproduces(parameter, baseline.committed(), &previous);
                            parameter.value = exact && std::isfinite(previous) && previous >= 0 && previous <= 1 ? previous : -1.0;
                            rollback = std::move(parameter);
                        }
                        const auto inverse = std::get<double>(rollback->value);
                        auto& reply = this->bridge->capture->reply;
                        if (inverse >= 0) {
                            reply.revert_present = 1;
                            reply.revert_kind = static_cast<unsigned>(ParameterKind::continuous);
                            reply.revert = inverse;
                        } else {
                            reply.revert_present = 0;
                            reply.revert_kind = 0;
                            reply.revert = 0;
                        }
                    }
                    return true;
                });
            };
        }
        for (auto* parameter : plugin->getParameters()) {
            const auto found = std::ranges::find(this->definition->metadata, parameter_id(*parameter), &Parameter::id);
            fields.push_back(found == this->definition->metadata.end() ? nullptr : &*found);
        }
        view.reset(plugin->createEditorAndMakeActive());
        if (!view) throw Error(ErrorCode::missing, "The VST3 plug-in could not open its editor");
        addAndMakeVisible(*view);
        addAndMakeVisible(apply);
        addAndMakeVisible(preview);
        preview.setVisible(static_cast<bool>(this->audition));
        addAndMakeVisible(status);
        apply.onClick = [this] { checkpoint(false); };
        preview.onClick = [this] { checkpoint(true); };
        const auto bounds = view->getLocalBounds();
        setSize(std::max(bounds.getWidth(), 400), std::max(bounds.getHeight(), 100) + 60);
        status.setColour(juce::Label::textColourId, juce::Colours::black);
        status.setText("Gestures save automatically. Use Apply after edits made inside the plug-in.", juce::dontSendNotification);
        plugin->addListener(this);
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
        plugin->removeListener(this);
        view.reset();
        if (reference) reference->releaseResources();
        plugin->releaseResources();
    }

    void restore(const DeviceState& state) {
        plugin->removeListener(this);
        plugin->releaseResources();
        definition->restore(*plugin, state);
        plugin->prepareToPlay(rate, 256);
        auto restored = read_state();
        if (bridge) baseline.restore(bridge->epoch, changes.load(), std::move(restored));
        else {
            baseline = presentation::Baseline(std::move(restored));
            baseline.unchanged(changes.load());
        }
        edits.restart(!bridge);
        looks = 0;
        silent = false;
        requested = 0;
        rollback.reset();
        gestures.store(0);
        last_sink = {};
        single.store(-1);
        blocked = false;
        plugin->addListener(this);
    }

    // Run live input through this instance so its meters and analyzers follow playback. Output is discarded.
    // Notifications raised by processing alone are not user edits and are ignored.
    void monitor(std::span<const float> l, std::span<const float> r, unsigned hz) {
        if (!hz || l.empty() || r.size() < l.size()) return;
        const auto channels = std::max(plugin->getTotalNumInputChannels(), plugin->getTotalNumOutputChannels());
        if (channels < 2) return;
        processing.store(true);
        if (hz != rate) {
            plugin->releaseResources();
            plugin->prepareToPlay(hz, 256);
            rate = hz;
        }
        juce::MidiBuffer midi;
        for (std::size_t offset = 0; offset < l.size(); offset += 256) {
            const auto count = static_cast<int>(std::min<std::size_t>(256, l.size() - offset));
            scratch.setSize(channels, count, false, false, true);
            scratch.clear();
            scratch.copyFrom(0, 0, l.data() + offset, count);
            scratch.copyFrom(1, 0, r.data() + offset, count);
            plugin->processBlock(scratch, midi);
            midi.clear();
        }
        processing.store(false);
    }

    bool dirty() const {
        return writers.load() || gestures.load() != 0 || (edits.touched() && baseline.dirty(changes.load()));
    }
    bool differs() {
        if (dirty()) return true;
        silent = edits.changed(read_state(), baseline.committed());
        return silent || dirty();
    }

    // `apply` is the button: the track gets what the editor holds, whoever changed it.
    void synchronize(bool apply = false) {
        try {
            if (gestures.load()) throw Error(ErrorCode::conflict, "Finish the instrument gesture first");
            const auto serial = changes.load();
            // Consume eligibility before capture. Later callbacks belong to a new batch.
            rollback.reset();
            auto live = incremental(single.exchange(-1));
            auto current = read_state();
            const bool changed = edits.changed(current, baseline.committed()) || (apply && current != baseline.committed());
            if (live && changed && !reproduces(*live, current)) live.reset();
            if (writers.load() || gestures.load() || serial != changes.load())
                throw Error(ErrorCode::conflict, "Instrument changed during capture. Retry Apply.");
            if (changed) {
                if (bridge) {
                    auto& proposal = *bridge->capture;
                    if (live) send_parameter(live->id, live->value);
                    baseline.propose(proposal.reply.request, serial, current);
                    std::ranges::copy(current.opaque.view(), proposal.preset.begin());
                    proposal.reply.preset_bytes = static_cast<unsigned>(current.opaque.size());
                    proposal.reply.proposal = proposal.reply.request;
                } else {
                    commit(current, std::move(live));
                    baseline = presentation::Baseline(std::move(current));
                    baseline.unchanged(serial);
                }
                last_sink = {};
            } else {
                cancel_preview();
                baseline.unchanged(serial);
            }
            silent = false;
            blocked = false;
        } catch (...) {
            cancel_preview();
            throw;
        }
    }

    void service(const ParameterSink& send) {
        // Plug-ins settle after they open or load a state. Look twice, so that the first click does not bring it along.
        if (looks < 30 && !edits.touched() && (++looks == 5 || looks == 30)) {
            try { edits.changed(read_state(), baseline.committed()); }
            catch (const std::exception&) {} // The next boundary reports it.
        }
        const auto serial = changes.load();
        if (!baseline.dirty(serial) || blocked || writers.load()) return;
        try {
            const auto index = single.load();
            const auto edit = incremental(index);
            const auto active = gestures.load();
            if (writers.load() || serial != changes.load()) return;
            if (serial != observed) {
                observed = serial;
                if (active && edit) {
                    last_sink = send;
                    send(edit->id, edit->value);
                } else if (!edit) cancel_preview();
                quiet = 0;
            }
            if (!active && (index >= 0 || ++quiet >= 5)) synchronize();
        } catch (const std::exception& e) {
            cancel_preview();
            blocked = true;
            status.setText(juce::String::fromUTF8(e.what()), juce::dontSendNotification);
            report(juce::String::fromUTF8(e.what()));
        }
    }

private:
    void cancel_preview() {
        if (auto sink = std::exchange(last_sink, {})) sink({}, 0.0);
    }

    // Replay the proposed change on an isolated component, never capture running DSP.
    bool reproduces(const DeviceParameter& edit, const DeviceState& expected, double* inverse = nullptr) {
        try {
            if (!reference) reference = create(definition->scan.description, {48'000, 256, 2, false});
            else reference->releaseResources();
            definition->restore(*reference, baseline.committed());
            reference->prepareToPlay(48'000, 256);
            const auto latency = reference->getLatencySamples();
            const auto tail = reference->getTailLengthSeconds();
            const auto layout = reference->getBusesLayout();
            for (auto* p : reference->getParameters()) {
                if (parameter_id(*p) != edit.id) continue;
                // The baseline can include a formerly opaque controller value.
                // Only use it for rollback if explicitly replaying it preserves every byte.
                if (inverse) *inverse = p->getValue();
                p->setValue(static_cast<float>(inverse ? *inverse : std::get<double>(edit.value)));
                juce::AudioBuffer<float> scratch(2, 1);
                scratch.clear();
                juce::MidiBuffer midi;
                reference->processBlock(scratch, midi);
                return reference->getLatencySamples() == latency && plugin->getLatencySamples() == latency &&
                       reference->getTailLengthSeconds() == tail && plugin->getTailLengthSeconds() == tail &&
                       reference->getBusesLayout() == layout && plugin->getBusesLayout() == layout &&
                       definition->capture(*reference) == expected;
            }
        } catch (...) { reference.reset(); }
        return false;
    }

    // Overlapping writers disqualify the batch. No waiting or vendor calls in listeners.
    struct Notification {
        Editor& owner;
        explicit Notification(Editor& editor) : owner(editor) {
            if (owner.writers.fetch_add(1)) owner.single.store(-2);
        }
        ~Notification() { ++owner.changes; --owner.writers; }
    };
    void audioProcessorParameterChangeGestureBegin(juce::AudioProcessor*, int index) override {
        edits.touch();
        Notification notification(*this);
        if (gestures.fetch_add(1) || index < 0) single.store(-2);
        gesture_index.store(index);
    }
    void audioProcessorParameterChangeGestureEnd(juce::AudioProcessor*, int index) override {
        if (processing.load() && !gestures.load()) return;
        Notification notification(*this);
        if (gesture_index.load() != index) single.store(-2);
        auto count = gestures.load();
        while (count && !gestures.compare_exchange_weak(count, count - 1)) {}
        if (!count) single.store(-2);
    }
    void audioProcessorParameterChanged(juce::AudioProcessor*, int index, float value) override {
        if (processing.load() && !gestures.load()) return;
        Notification notification(*this);
        int expected = -1;
        if (gestures.load() != 1 || index != gesture_index.load() || !std::isfinite(value) || value < 0 || value > 1 ||
            (!single.compare_exchange_strong(expected, index) && expected != index))
            single.store(-2);
        latest.store(value);
    }
    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& details) override {
        if (processing.load() && !gestures.load()) return;
        if (details.programChanged || details.latencyChanged || details.parameterInfoChanged ||
            details.nonParameterStateChanged) {
            Notification notification(*this);
            single.store(-2);
            if (details.parameterInfoChanged) metadata_changed.store(true);
        }
    }
    std::optional<DeviceParameter> incremental(int index) const {
        if (!definition->scan.description.isInstrument || metadata_changed.load() || index < 0 || static_cast<std::size_t>(index) >= fields.size()) return {};
        const auto* field = fields[static_cast<std::size_t>(index)];
        if (!field || field->kind != ParameterKind::continuous) return {};
        return DeviceParameter{field->id, field->value(latest.load())};
    }
    DeviceState read_state() {
        juce::AudioBuffer<float> scratch(2, 1);
        scratch.clear();
        juce::MidiBuffer midi;
        // Deliver queued controller updates to the editor's independent component.
        plugin->processBlock(scratch, midi);
        return definition->capture(*plugin);
    }
    void send_parameter(std::string_view id, ParameterValue value) {
        auto& reply = bridge->capture->reply;
        presentation::require_frame(id.size() <= reply.parameter.size());
        std::ranges::copy(id, reply.parameter.begin());
        reply.parameter_bytes = static_cast<unsigned>(id.size());
        reply.value_kind = static_cast<unsigned>(ParameterKind::continuous);
        reply.value = std::get<double>(value);
    }
    void checkpoint(bool play) {
        if (bridge) {
            requested = play ? 2 : 1;
            return;
        }
        try {
            synchronize(true);
            status.setText("Track state saved to the current revision.", juce::dontSendNotification);
            if (play && audition) audition();
        } catch (const std::exception& e) {
            status.setText(juce::String::fromUTF8(e.what()), juce::dontSendNotification);
            report(juce::String::fromUTF8(e.what()));
        }
    }

    std::shared_ptr<const Definition> definition;
    std::unique_ptr<juce::AudioPluginInstance> plugin;
    std::unique_ptr<juce::AudioProcessorEditor> view;
    std::function<void(DeviceState, std::optional<DeviceParameter>)> commit;
    std::function<void()> audition;
    std::function<void(juce::String)> report;
    std::vector<const Parameter*> fields;
    std::unique_ptr<juce::AudioPluginInstance> reference;
    std::atomic<int> writers{}, gestures{}, gesture_index{-1}, single{-1};
    std::atomic<bool> metadata_changed{}, processing{};
    unsigned rate{48'000};
    juce::AudioBuffer<float> scratch;
    std::atomic<float> latest{};
    std::atomic<std::uint64_t> changes{};
    std::uint64_t observed{};
    int quiet{};
    bool blocked{}, silent{};
    ParameterSink last_sink;
    presentation::Baseline baseline;
    presentation::Edits edits;
    int looks{};
    presentation::Bridge* bridge{};
    int requested{};
    std::optional<DeviceParameter> rollback;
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
    if (!setup.rate || !setup.max_block || setup.max_block > 256 || setup.channels != 2)
        throw Error(ErrorCode::invalid, "VST3 requires a valid sample rate, stereo and blocks of 1 to 256 frames");
    juce::AudioPluginFormatManager manager;
    manager.addFormat(std::make_unique<juce::VST3PluginFormat>());
    juce::String error;
    auto plugin = manager.createPluginInstance(description, setup.rate, static_cast<int>(setup.max_block), error);
    if (!plugin) throw Error(ErrorCode::missing, "Could not instantiate VST3: " + error.toStdString());
    plugin->releaseResources();
    auto layout = plugin->getBusesLayout();
    for (auto& input : layout.inputBuses) input = juce::AudioChannelSet::disabled();
    for (auto& output : layout.outputBuses) output = juce::AudioChannelSet::disabled();
    if (description.isInstrument) {
        if (layout.outputBuses.isEmpty() || !plugin->acceptsMidi())
            throw Error(ErrorCode::invalid, "VST3 requires a MIDI instrument with a stereo main output");
        layout.outputBuses.getReference(0) = juce::AudioChannelSet::stereo();
        if (!plugin->setBusesLayout(layout) || plugin->getBusesLayout() != layout)
            throw Error(ErrorCode::invalid, "VST3 instrument rejected stereo output with auxiliary buses disabled");
        return plugin;
    }
    // Insert effects need a stereo main input and output. Sidechain and auxiliary buses stay disabled.
    if (layout.inputBuses.isEmpty() || layout.outputBuses.isEmpty())
        throw Error(ErrorCode::invalid, "VST3 effect requires a main input and output");
    layout.inputBuses.getReference(0) = juce::AudioChannelSet::stereo();
    layout.outputBuses.getReference(0) = juce::AudioChannelSet::stereo();
    if (!plugin->setBusesLayout(layout) || plugin->getBusesLayout() != layout)
        throw Error(ErrorCode::invalid, "VST3 effect rejected stereo input and output with auxiliary buses disabled");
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

namespace {
std::shared_ptr<const Registration> describe(const ScanEntry&, bool isolated);
}

struct Host::Impl {
    Impl(DeviceCatalog& devices, std::function<void(std::string_view)> changed) : devices(devices), changed(std::move(changed)) {}
    DeviceCatalog& devices;
    std::function<void(std::string_view)> changed;
    std::vector<std::shared_ptr<const Registration>> registrations;
    std::unique_ptr<Library> library;
    bool local_reference{};
    bool loaded(const std::string& type) const {
        return std::ranges::any_of(registrations, [&](const auto& entry) { return entry->provider.id == type; });
    }
    void publish(std::shared_ptr<const Registration>);
};

Host::Host(DeviceCatalog& devices, std::function<void(std::string_view)> changed, bool local_reference)
    : impl(std::make_unique<Impl>(devices, std::move(changed))) {
    impl->local_reference = local_reference;
}
Host::~Host() = default;

void Host::start_library(std::function<void(juce::String, bool)> status, std::function<void()> offers_changed) {
    if (impl->library) return;
    impl->library = std::make_unique<Library>(std::move(status), std::move(offers_changed));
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
    return {[attempt, isolated = !impl->local_reference] {
                try { attempt->result = describe(attempt->entry, isolated); }
                catch (const std::exception& error) { attempt->error = error.what(); }
            },
            [this, attempt] {
                // An agent request can load the same class while this one was starting.
                if (impl->loaded(attempt->entry.type)) return;
                const auto& name = attempt->entry.description.name;
                try {
                    if (!attempt->result) throw Error(ErrorCode::invalid, attempt->error.empty() ? "Loading was cancelled" : attempt->error);
                    impl->publish(attempt->result);
                } catch (const std::exception& error) {
                    if (impl->library) impl->library->failed_to_load(name, juce::String::fromUTF8(error.what()));
                    throw Error(ErrorCode::invalid, (name + ": " + error.what()).toStdString());
                }
            }};
}

std::string Host::admit(const ScanEntry& entry) {
    impl->publish(describe(entry, !impl->local_reference));
    return entry.type;
}

namespace {
// ADR-080: a .vstpreset file holds the bytes that follow the digest in a device state.
DevicePresetFiles preset_files(std::shared_ptr<const Definition> definition,
                               std::function<std::unique_ptr<RetainedProcessor>(const DeviceState&, ProcessorSetup)> make) {
    constexpr ProcessorSetup offline{48'000, 256, 2, true};
    DevicePresetFiles files{".vstpreset", device_max_opaque - digest_length};
    files.check = [definition](std::span<const std::uint8_t> header) { check_preset_header(header, definition->scan.type); };
    files.read = [definition, make, offline](std::span<const std::uint8_t> bytes) {
        DeviceState state{definition->scan.type, 1};
        std::vector<std::uint8_t> opaque(definition->binary->digest.begin(), definition->binary->digest.end());
        opaque.insert(opaque.end(), bytes.begin(), bytes.end());
        state.opaque = std::move(opaque);
        validate_device_state(state);
        definition->validate(state);
        make(state, offline)->activate(); // The plug-in itself decides whether it takes the content.
        return state;
    };
    files.write = [definition, make, offline](const DeviceState& state) {
        auto saved = state;
        if (!state.parameters.empty()) {
            const auto instance = make(state, offline);
            instance->activate();
            // One silent block hands the explicit values to the component, which then saves them.
            std::array<float, 32> left{}, right{};
            instance->process({0, {0}, 120'000, 4, 4, false}, {}, left, right);
            saved = instance->capture();
        }
        definition->validate(saved);
        const auto content = saved.opaque.view().subspan(digest_length);
        return std::vector<std::uint8_t>(content.begin(), content.end());
    };
    return files;
}

// Verifies the binary and reads the class description. Isolated classes are described by their own process, so
// this may run on any thread for them. A local reference stays on the message thread.
std::shared_ptr<const Registration> describe(const ScanEntry& entry, bool isolated) {
    const auto target = target_of(entry);
    const auto binary = isolated ? ::kj::hosting::pin_binary(target) :
        std::make_shared<LockedBinary>(juce::File(juce::String::fromUTF8(target.binary.c_str())));
    if (entry.fingerprint != binary->digest)
        throw Error(ErrorCode::conflict, "The VST3 binary changed since discovery. Scan it again.");
    auto definition = std::make_shared<Definition>(entry, binary);
    if (isolated) definition->describe_remote();
    else {
        auto plugin = create(entry.description, {48'000, 256, 2, false});
        if (identity(preset(*plugin)) != entry.type)
            throw Error(ErrorCode::conflict, "The instantiated class differs from the class discovered by the scanner");
        definition->describe(*plugin);
        definition->defaults = definition->capture(*plugin);
        definition->editor = plugin->hasEditor();
    }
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
    provider.format = "VST3";
    provider.parameters = definition->descriptors;
    provider.post_note_seconds = device_max_tail_seconds;
    provider.validate = [definition](const DeviceState& state) { definition->validate(state); };
    provider.adopt = [definition](const DeviceState& state) { return definition->adopt(state); };
    if (isolated) {
        provider.create_processor = [definition, validate = provider.validate](const DeviceState& state, ProcessorSetup setup) {
            return ::kj::hosting::remote_processor(target_of(definition->scan), state, setup, definition->descriptors, validate);
        };
        provider.create_inspector = [definition, validate = provider.validate](const DeviceState& state) {
            return ::kj::hosting::remote_inspector(target_of(definition->scan), state, definition->descriptors, validate);
        };
        // Transport requests an owner clear at discontinuities. The owner only queues a flag.
        provider.affinity.clear = true;
        provider.isolated_processing = true;
        provider.keeps_notes = true; // The processor pairs notes by pitch.
    } else {
        provider.create_processor = [definition](const DeviceState& state, ProcessorSetup setup) {
            return std::make_unique<Processor>(definition, state, setup);
        };
        provider.create_inspector = [definition](const DeviceState& state) { return std::make_unique<Inspector>(definition, state); };
        provider.affinity = {true, true, true, true, true, true};
    }
    provider.preset_files = preset_files(definition, provider.create_processor);
    provider.sparse_parameters = true;
    provider.initial_state = [definition] { return definition->defaults; };
    return entry_owner;
}
} // namespace

void Host::Impl::publish(std::shared_ptr<const Registration> entry) {
    const auto& provider = entry->provider;
    registrations.reserve(registrations.size() + 1);
    const std::shared_ptr<const InstrumentProvider> shared(entry, &provider);
    if (entry->definition->scan.description.isInstrument) devices.admit(shared);
    else devices.admit_effect(shared);
    registrations.push_back(std::move(entry));
    if (changed) changed(provider.id);
}

EditorSession Host::open_editor(const DeviceState& state, void* main_window,
    std::function<void(DeviceState, std::optional<DeviceParameter>)> commit,
    std::function<void()> audition, std::function<void(juce::String)> report) {
    const auto entry = std::ranges::find_if(impl->registrations, [&](const auto& item) { return item->provider.id == state.type; });
    if (entry == impl->registrations.end() || !(*entry)->definition->editor)
        throw Error(ErrorCode::missing, "Original plug-in editor is unavailable");
    const auto definition = (*entry)->definition;
    return presentation::open(definition->scan, state, static_cast<HWND>(main_window),
        [definition](const DeviceState& next, const std::optional<DeviceParameter>& edit) {
            definition->validate(next);
            if (edit) {
                const auto& fields = definition->metadata;
                const auto field = std::ranges::find(fields, edit->id, &Parameter::id);
                presentation::require_frame(field != fields.end() && field->kind == ParameterKind::continuous);
            }
        }, std::move(commit), std::move(audition), std::move(report));
}

bool Host::has_editor(const InstrumentProvider* provider) const {
    return std::ranges::any_of(impl->registrations, [&](const auto& entry) {
        return &entry->provider == provider && entry->definition->editor;
    });
}

std::pair<std::unique_ptr<juce::Component>, EditorSession> Host::make_editor(const DeviceState& state, std::function<void(DeviceState, std::optional<DeviceParameter>)> commit,
                                                  std::function<void()> audition, std::function<void(juce::String)> report, ::kj::hosting::presentation::Bridge* bridge) {
    const auto entry = std::ranges::find_if(impl->registrations, [&](const auto& item) { return item->provider.id == state.type; });
    if (entry == impl->registrations.end()) throw Error(ErrorCode::missing, "Original plug-in editor is unavailable");
#ifndef KJ_EDITOR_REFERENCE_TEST
    if (!impl->local_reference || !bridge)
        throw Error(ErrorCode::conflict, "Original editor requires a dedicated presentation host");
#endif
    auto editor = std::make_unique<Editor>((*entry)->definition, state, std::move(commit), std::move(audition), std::move(report), bridge);
    const auto guard = juce::Component::SafePointer<Editor>(editor.get());
    EditorSession session{
        [guard] { return guard && guard->dirty(); },
        [guard] { return guard && guard->differs(); },
        [guard] { if (guard) guard->synchronize(); },
        [guard](const ParameterSink& send) { if (guard) guard->service(send); },
        [guard](const DeviceState& next) { if (guard) guard->restore(next); },
        [guard](std::span<const float> l, std::span<const float> r, unsigned rate) { if (guard) guard->monitor(l, r, rate); }};
    return {std::move(editor), std::move(session)};
}

} // namespace kj::vst3
