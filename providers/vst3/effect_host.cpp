#include "editor_channel.hpp"
#include <future>

namespace kj::vst3 {
namespace isolation {
namespace {
void put(Text& destination, std::string_view value) {
    check(value.size() < destination.size(), "Plug-in metadata exceeds field limit");
    std::ranges::copy(value, destination.begin());
    destination[value.size()] = 0;
}

void write_preset(Preset& out, const DeviceState& state, U64 sequence) {
    validate_device_state(state);
    check(state.parameters.empty() && state.opaque.size() <= out.data.size(), "Invalid captured preset");
    out.head = header<Preset>(Kind::captured, sequence);
    out.bytes = static_cast<U32>(state.opaque.size());
    std::ranges::copy(state.opaque.view(), out.data.begin());
}

void write_description(Description& out, const InstrumentProvider& provider, bool editor) {
    out.head = header<Description>(Kind::describe, 1);
    out.editor = editor;
    write_preset(out.defaults, provider.initial_state(), 1);
    check(provider.parameters.size() <= out.fields.size(), "Too many plug-in parameters");
    out.count = 0;
    for (const auto& descriptor : provider.parameters) {
        auto& field = out.fields[out.count++];
        put(field.id, descriptor.id);
        put(field.label, descriptor.label);
        field.initial = {std::visit([](auto value) { return static_cast<double>(value); }, descriptor.initial),
                         static_cast<U32>(descriptor.kind)};
        field.steps = descriptor.kind == ParameterKind::continuous ? 0u : static_cast<U32>(descriptor.maximum);
        check(descriptor.choices.size() <= field.choices.size(), "Too many plug-in choices");
        for (std::size_t i = 0; i < descriptor.choices.size(); ++i)
            put(field.choices[i], descriptor.choices[i].label);
    }
}

// The child owns all vendor calls. Keep its message queue responsive while idle.
// Closing the parent job always reaps this thread, even during a vendor call.
void wait_request(HANDLE event) {
    for (;;) {
        const auto result = MsgWaitForMultipleObjectsEx(1, &event, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (result == WAIT_OBJECT_0) return;
        check(result == WAIT_OBJECT_0 + 1, "Plug-in request failed");
        MSG message{};
        for (int i = 0; i < 32 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
            check(message.message != WM_QUIT, "Plug-in child shutting down");
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
}

int child_main(const juce::StringArray& args) {
    const bool window = args[0] == "--vst3-editor-child";
    check(args.size() == (window ? 8 : 7), "invalid handle list");
    const auto inherited = [&](int index) {
        return reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(args[index].getLargeIntValue()));
    };
    View view(inherited(2));
    const HANDLE request[]{inherited(3), inherited(4)};
    const HANDLE reply[]{inherited(5), inherited(6)};
    const auto s = std::make_unique<Start>(view.data->start);
    check(valid(*s) && s->child == GetCurrentProcessId() && parent_matches(s->parent), "invalid start");
    check(args[0] == "--isolation-probe-child" || window == (s->editor != 0), "Invalid plug-in role");
    check(juce::File::isAbsolutePath(args[1]), "Invalid plug-in path");
    const juce::File path(args[1]);
    const LockedBinary binary(path);
    check(std::equal(binary.digest.begin(), binary.digest.end(), s->preset.begin()), "binary changed");
    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> descriptions;
    format.findAllTypesForFile(descriptions, path.getFullPathName());
    check(descriptions.size() <= 32, "Too many plug-in classes");
    const juce::PluginDescription* match{};
    for (const auto* candidate : descriptions) {
        if (candidate->uniqueId != s->uid || candidate->isInstrument != (s->instrument != 0)) continue;
        check(!match, "Ambiguous plug-in class");
        match = candidate;
    }
    check(match, "Plug-in class unavailable");
    auto description = *match;
    description.fileOrIdentifier = path.getFullPathName();
    DeviceCatalog catalog;
    Host host(catalog, {}, true);
    const auto id = host.admit({description, "vst3." + std::string(s->class_id.begin(), s->class_id.end()), binary.digest});
    const auto* provider = s->instrument ? catalog.find(id) : catalog.processor_effect(id);
    check(provider != nullptr, "missing provider");
    if (s->admission) {
        write_description(view.data->description, *provider, host.has_editor(provider));
        view.data->ready = {header<Ready>(Kind::ready, 1), s->instrument ? 0u : 2u, 2, static_cast<U32>(provider->parameters.size()), 0, 0};
        check(SetEvent(reply[0]) != 0, "Admission signal failed");
        return 0;
    }
    DeviceState state{id, 1};
    state.opaque = std::vector<std::uint8_t>(s->preset.begin(), s->preset.begin() + s->preset_bytes);
    const auto count = view.data->override_count;
    check(count <= device_max_parameters, "Too many plug-in overrides");
    for (U32 i = 0; i < count; ++i) {
        const auto item = view.data->overrides[i];
        state.parameters.push_back({std::string(read_text(item.id)), decode(item.value)});
    }
    state = s->instrument ? catalog.effective(state) : catalog.effective_effect(state);
    if (window) return presentation::run_window(host, description.name, state, *s, *view.data, inherited(7), request[0], reply[0]);
    if (s->editor) {
        auto editor = host.make_editor(state, [](DeviceState, auto) {}, [] {}, [](auto) {});
        return editor.first ? 0 : 1;
    }
    auto instance = provider->create_processor(state, {s->rate, s->block, 2, s->offline != 0});
    const auto timing = instance->activate();
    const Ready ready{header<Ready>(Kind::ready, 1), s->instrument ? 0u : 2u, 2,
                      static_cast<U32>(provider->parameters.size()), timing.latency, timing.tail};
    check(valid(ready, *s), "bad timing");
    view.data->ready = ready;
    check(SetEvent(reply[0]) != 0, "ready signal");
    // The audio callback waits on this thread. At normal priority any busy process could
    // starve it past the deadline. Offline children keep the default priority.
    if (!s->offline)
        check(SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) != 0, "Audio priority failed");
    std::array<ProcessorEvent, event_limit> events{};
    for (U64 sequence = 2;; ++sequence) {
        const auto slot = sequence % 2;
        wait_request(request[slot]);
        const auto r = view.data->requests[slot];
        if (framed(r, Kind::stop, sequence)) break;
        if (framed(r, Kind::capture, sequence)) {
            write_preset(view.data->captured, instance->capture(), sequence);
            check(SetEvent(reply[slot]) != 0, "Capture signal failed");
            continue;
        }
        check(valid(r, sequence, s->block, s->instrument != 0), "bad request");
        const auto& changes = view.data->changes[slot];
        const auto updates = changes.count;
        const auto clear = changes.clear;
        check(updates <= device_max_descriptors && clear <= 1, "Invalid plug-in changes");
        if (clear) instance->clear();
        for (U32 i = 0; i < updates; ++i) {
            const auto update = changes.entries[i];
            const auto key = read_text(update.id);
            check(valid_device_id(key) && std::isfinite(update.value) && update.value >= 0 && update.value <= 1 &&
                  instance->deliver(key, update.value), "Plug-in automation rejected");
        }
        for (U32 i = 0; i < r.count; ++i) {
            const auto& e = r.events[i];
            events[i] = {e.offset, e.pitch, e.velocity, e.occurrence, (e.flags & 1) != 0, static_cast<ProcessorEventKind>(e.flags >> 1)};
        }
        Result output{header<Result>(Kind::result, sequence), r.frames, 0, 0, r.pcm};
        if (r.reset) instance->reset();
        instance->process({r.frame, {r.tick}, r.tempo, r.numerator, r.denominator, r.loop != 0},
                          {events.data(), r.count}, {output.pcm.left.data(), r.frames},
                          {output.pcm.right.data(), r.frames});
        output.timing_changed = instance->timing_changed();
        view.data->results[slot] = output;
        view.data->results[slot].completed = now();
        check(SetEvent(reply[slot]) != 0, "result signal");
    }
    instance->deactivate();
    return 0;
}


// Playback preparation and render jobs already run on workers. Synchronous clients
// (first use and verification renders) must not construct children on the GUI thread.
template<class F>
auto prepare_on_worker(F operation) {
    auto* messages = juce::MessageManager::getInstanceWithoutCreating();
    if (messages && messages->isThisTheMessageThread())
        return std::async(std::launch::async, std::move(operation)).get();
    return operation();
}

class RemoteProcessor final : public RetainedProcessor {
public:
    RemoteProcessor(const ScanEntry& entry, const DeviceState& state, ProcessorSetup setup,
                    std::span<const ParameterDescriptor> parameters,
                    std::function<void(const DeviceState&)> validator)
        : type(state.type), validate(std::move(validator)), peer(entry, state, setup, false) {
        check(parameters.size() == peer.ready.parameters, "Plug-in parameter layout changed");
        for (const auto& descriptor : parameters)
            if (descriptor.kind == ParameterKind::continuous) controls.emplace_back(descriptor.id);
        values = std::make_unique<std::atomic<double>[]>(controls.size());
        for (std::size_t i = 0; i < controls.size(); ++i) values[i].store(empty);
    }

    ProcessorTiming activate() override {
        check(link.activate(*peer.local, peer.ready), "Invalid plug-in activation");
        return {peer.ready.latency, peer.ready.tail};
    }
    void reset() noexcept override { link.reset(); }
    void clear() override { peer.pending->clear = 1; }

    bool deliver(std::string_view id, ParameterValue value) noexcept override {
        const auto* scalar = std::get_if<double>(&value);
        if (!scalar || !std::isfinite(*scalar) || *scalar < 0 || *scalar > 1) return false;
        const auto control = std::ranges::find(controls, id);
        if (control == controls.end()) return false;
        const auto index = static_cast<std::size_t>(control - controls.begin());
        values[index].store(*scalar, std::memory_order_relaxed);
        dirty.store(true, std::memory_order_release);
        return true;
    }

    void process(ProcessorContext context, std::span<const ProcessorEvent> events,
                 std::span<float> left, std::span<float> right) noexcept override {
        // Only the consumer writes the mapping. Retain the latest values locally
        // while a late child owns its slot, even across a skipped callback.
        auto& pending = *peer.pending;
        if (dirty.exchange(false, std::memory_order_acquire)) {
            for (std::size_t i = 0; i < controls.size(); ++i) {
                const auto value = values[i].exchange(empty, std::memory_order_relaxed);
                if (value == empty) continue;
                auto& index = indices[i];
                if (!index) {
                    index = ++pending.count;
                    auto& key = pending.entries[index - 1].id;
                    std::ranges::copy(controls[i], key.begin());
                    key[controls[i].size()] = 0;
                }
                pending.entries[index - 1].value = value;
            }
        }
        const auto count = pending.count;
        const auto began = Peer::Clock::now();
        peer.deadline = wait_limit(began, context.deadline);
        const bool expired = context.deadline != Peer::Clock::time_point{} && began >= peer.deadline;
        link.process(peer, context, events, left, right, expired);
        if (count && !pending.count) indices.fill(0);
    }
    bool timing_changed() const noexcept override { return link.timing_changed(); }
    bool processing_failed() const noexcept override { return link.status().phase != Phase::running; }

    ProcessorHealth health() const noexcept override {
        const auto status = link.status();
        const auto reason = status.reason == Reason::deadline ? ProcessorFault::timeout :
                            status.reason == Reason::exited ? ProcessorFault::exited :
                            status.reason == Reason::protocol ? ProcessorFault::invalid_reply :
                            status.reason == Reason::io ? ProcessorFault::communication : ProcessorFault::none;
        return {reason, status.underruns};
    }
    bool disconnected() const noexcept override {
        return WaitForSingleObject(peer.process.value, 0) != WAIT_TIMEOUT;
    }

    void deactivate() noexcept override {
        if (processing_failed()) return;
        try { peer.stop(); }
        catch (...) { link.fail(Reason::exited); }
    }
    DeviceState capture() const override {
        const auto sequence = link.control_sequence();
        check(sequence && sequence == peer.sequence, "Plug-in is unavailable for capture");
        Request request{};
        const auto slot = static_cast<unsigned>(sequence % 2);
        peer.submit(request, slot, Kind::capture);
        check(peer.wait(slot, 5000) == WAIT_OBJECT_0, "Plug-in capture failed");
        const auto snapshot = std::make_unique<Preset>(peer.view.data->captured);
        auto state = read_preset(*snapshot, type, sequence);
        validate(state);
        return state;
    }
private:
    static_assert(std::atomic<double>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);
    static constexpr double empty = -1;
    std::vector<std::string> controls;
    std::unique_ptr<std::atomic<double>[]> values;
    std::array<U32, device_max_descriptors> indices{};
    std::atomic<bool> dirty{};
    std::string type;
    std::function<void(const DeviceState&)> validate;
    mutable Peer peer;
    mutable BlockLink link;
};
} // namespace

DeviceState read_preset(const Preset& p, const std::string& id, U64 sequence) {
    check(framed(p, Kind::captured, sequence) && p.bytes >= 120 && p.bytes <= p.data.size(),
          "Invalid plug-in checkpoint size");
    DeviceState state{id, 1};
    state.opaque = std::vector<std::uint8_t>(p.data.begin(), p.data.begin() + p.bytes);
    validate_device_state(state);
    return state;
}

std::shared_ptr<LockedBinary> pin_binary(const ScanEntry& entry) {
    return prepare_on_worker([&] {
        return std::make_shared<LockedBinary>(juce::File(entry.description.fileOrIdentifier));
    });
}

std::unique_ptr<Description> describe_remote(const ScanEntry& entry) {
    return prepare_on_worker([&] {
        Peer peer(entry, DeviceState{entry.type, 1}, ProcessorSetup{48000, 256, 2, false}, true);
        auto result = std::make_unique<Description>(peer.view.data->description);
        check(framed(*result, Kind::describe, 1) && result->editor <= 1 &&
              result->count == peer.ready.parameters && result->count <= result->fields.size(),
              "Invalid plug-in metadata");
        return result;
    });
}

std::unique_ptr<RetainedProcessor> remote_processor(const ScanEntry& entry, const DeviceState& state,
        ProcessorSetup setup, std::span<const ParameterDescriptor> parameters,
        std::function<void(const DeviceState&)> validate) {
    if (setup.rate < 8000 || setup.rate > 384000 || !setup.max_block ||
        setup.max_block > frames_limit || setup.channels != 2)
        throw Error(ErrorCode::invalid, "Invalid plug-in setup");
    return prepare_on_worker([&] {
        validate(state);
        return std::make_unique<RemoteProcessor>(entry, state, setup, parameters, std::move(validate));
    });
}
} // namespace isolation

int processor_child(const juce::StringArray& args) noexcept {
    try { return isolation::child_main(args); }
    catch (const Error& e) { return e.code == ErrorCode::limit ? isolation::limit_exit : 1; }
    catch (...) { return 1; }
}
} // namespace kj::vst3
