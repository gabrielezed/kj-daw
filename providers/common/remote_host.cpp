#include "remote_host.hpp"
#include <juce_events/juce_events.h>
#include <future>

namespace kj::hosting {
namespace {
void write_preset(Preset& out, const DeviceState& state, U64 sequence) {
    validate_device_state(state);
    check(state.parameters.empty() && state.opaque.size() <= out.data.size(), "Invalid captured preset");
    out.head = header<Preset>(Kind::captured, sequence);
    out.bytes = static_cast<U32>(state.opaque.size());
    std::ranges::copy(state.opaque.view(), out.data.begin());
}

void write_description(Description& out, const LocalPlugin& plugin) {
    out.head = header<Description>(Kind::describe, 1);
    out.editor = plugin.editor;
    write_preset(out.defaults, plugin.defaults, 1);
    check(plugin.parameters.size() <= out.fields.size(), "Too many plug-in parameters");
    out.count = 0;
    for (const auto& descriptor : plugin.parameters) {
        auto& field = out.fields[out.count++];
        field = {};
        put_text(field.id, descriptor.id);
        put_text(field.label, descriptor.label);
        field.initial = {std::visit([](auto value) { return static_cast<double>(value); }, descriptor.initial),
                         static_cast<U32>(descriptor.kind)};
        field.steps = descriptor.kind == ParameterKind::continuous ? 0u
            : descriptor.maximum > 0 && descriptor.maximum <= UINT32_MAX ? static_cast<U32>(descriptor.maximum)
            : descriptor.kind == ParameterKind::boolean ? 1u : 1u;
        check(descriptor.choices.size() <= field.choices.size(), "Too many plug-in choices");
        for (std::size_t i = 0; i < descriptor.choices.size(); ++i)
            put_text(field.choices[i], descriptor.choices[i].label);
        field.minimum = descriptor.minimum;
        field.maximum = descriptor.maximum;
        field.step = descriptor.step;
        field.scale = static_cast<U32>(descriptor.scale);
        field.flags = descriptor.automatable ? field_automatable : 0u;
        put_text(field.unit, descriptor.unit);
    }
}

void answer_question(Answer& out, const Question& question, DeviceInspector& inspector, std::size_t parameters, U64 sequence) {
    check(framed(question, Kind::inspect, sequence) && question.match <= 1, "Invalid inspection request");
    out.count = out.refused = 0;
    if (question.match) {
        check(question.parameter < parameters, "Invalid inspected parameter");
        try {
            const auto found = inspector.match(question.parameter, read_text(question.text));
            auto& item = out.displays[0];
            item.value = encode_value(found.value);
            put_text(item.text, found.text);
            out.count = 1;
        } catch (const Error& error) {
            if (error.code != ErrorCode::invalid) throw;
            out.refused = 1;
            const std::string_view reason(error.what());
            const auto length = std::min(reason.size(), out.reason.size() - 1);
            std::ranges::copy(reason.substr(0, length), out.reason.begin());
            out.reason[length] = 0;
        }
    } else {
        const auto values = inspector.read();
        check(values.size() == parameters, "Plug-in parameter layout changed");
        for (const auto& value : values) {
            auto& item = out.displays[out.count++];
            item = {};
            item.value = encode_value(value.value);
            put_text(item.text, value.text);
            put_text(item.initial, value.default_text);
            put_text(item.unit, value.unit);
        }
    }
    out.head = header<Answer>(Kind::inspected, sequence);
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

template<class F>
auto prepare_on_worker(F operation) {
    auto* messages = juce::MessageManager::getInstanceWithoutCreating();
    if (messages && messages->isThisTheMessageThread())
        return std::async(std::launch::async, std::move(operation)).get();
    return operation();
}

class RemoteProcessor final : public RetainedProcessor {
    struct Control {
        std::string id;
        ParameterKind kind;
        double minimum, maximum;
        std::vector<std::int32_t> choices;
    };
public:
    RemoteProcessor(const PluginTarget& target, const DeviceState& state, ProcessorSetup setup,
                    std::span<const ParameterDescriptor> parameters,
                    std::function<void(const DeviceState&)> validator)
        : type(state.type), validate(std::move(validator)), peer(target, state, setup, false) {
        check(parameters.size() == peer.ready.parameters, "Plug-in parameter layout changed");
        controls.reserve(parameters.size());
        for (const auto& descriptor : parameters) {
            Control control{std::string(descriptor.id), descriptor.kind, descriptor.minimum, descriptor.maximum, {}};
            if (control.kind == ParameterKind::choice)
                for (const auto& choice : descriptor.choices) control.choices.push_back(choice.value);
            controls.push_back(std::move(control));
        }
        values = std::make_unique<std::atomic<double>[]>(controls.size());
        present = std::make_unique<std::atomic<bool>[]>(controls.size());
        for (std::size_t i = 0; i < controls.size(); ++i) {
            values[i].store(0);
            present[i].store(false);
        }
    }

    ProcessorTiming activate() override {
        check(link.activate(*peer.local, peer.ready), "Invalid plug-in activation");
        return {peer.ready.latency, peer.ready.tail};
    }
    void reset() noexcept override { link.reset(); }
    void clear() override { peer.pending->clear = 1; }

    bool deliver(std::string_view id, ParameterValue value) noexcept override {
        std::size_t index{};
        for (; index < controls.size(); ++index)
            if (controls[index].id == id) break;
        if (index == controls.size()) return false;
        const auto& control = controls[index];
        double scalar{};
        if (control.kind == ParameterKind::boolean) {
            const auto* boolean = std::get_if<bool>(&value);
            if (!boolean) return false;
            scalar = *boolean ? 1.0 : 0.0;
        } else if (control.kind == ParameterKind::continuous) {
            const auto* real = std::get_if<double>(&value);
            if (!real || !std::isfinite(*real) || *real < control.minimum || *real > control.maximum) return false;
            scalar = *real;
        } else {
            const auto* whole = std::get_if<std::int32_t>(&value);
            if (!whole || *whole < control.minimum || *whole > control.maximum) return false;
            if (control.kind == ParameterKind::choice &&
                std::ranges::find(control.choices, *whole) == control.choices.end()) return false;
            scalar = *whole;
        }
        values[index].store(scalar, std::memory_order_relaxed);
        present[index].store(true, std::memory_order_release);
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
                if (!present[i].exchange(false, std::memory_order_acquire)) continue;
                const auto scalar = values[i].load(std::memory_order_relaxed);
                auto& index = indices[i];
                if (!index) {
                    if (pending.count == pending.entries.size()) continue;
                    index = ++pending.count;
                    auto& key = pending.entries[index - 1].id;
                    std::ranges::copy(controls[i].id, key.begin());
                    key[controls[i].id.size()] = 0;
                }
                auto& target = pending.entries[index - 1].value;
                if (controls[i].kind == ParameterKind::boolean)
                    target = {scalar, static_cast<U32>(ParameterKind::boolean)};
                else if (controls[i].kind == ParameterKind::continuous)
                    target = {scalar, static_cast<U32>(ParameterKind::continuous)};
                else
                    target = {scalar, static_cast<U32>(ParameterKind::integer)};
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
    std::vector<Control> controls;
    std::unique_ptr<std::atomic<double>[]> values;
    std::unique_ptr<std::atomic<bool>[]> present;
    std::array<U32, device_max_descriptors> indices{};
    std::atomic<bool> dirty{};
    std::string type;
    std::function<void(const DeviceState&)> validate;
    mutable Peer peer;
    mutable BlockLink link;
};

// Text from a plug-in reaches clients as JSON, so anything that is not a valid name becomes empty.
std::string shown(const Text& field) {
    const auto text = read_text(field);
    return valid_name(text) ? std::string(text) : std::string{};
}

class RemoteInspector final : public DeviceInspector {
public:
    RemoteInspector(const PluginTarget& target, const DeviceState& state, std::span<const ParameterDescriptor> parameters)
        : parameters(parameters), peer(target, state, {48000, frames_limit, 2, true}, false, false, false, nullptr, true) {
        check(parameters.size() == peer.ready.parameters, "Plug-in parameter layout changed");
    }
    ~RemoteInspector() override {
        try { peer.stop(); } catch (...) {} // The job ends a child that does not answer.
    }

    std::vector<ParameterDisplay> read() override {
        const auto answer = ask({});
        check(!answer->refused && answer->count == parameters.size(), "Invalid plug-in values");
        std::vector<ParameterDisplay> values;
        values.reserve(parameters.size());
        for (std::size_t i = 0; i < parameters.size(); ++i) {
            const auto& item = answer->displays[i];
            values.push_back({value(parameters[i], item.value), shown(item.text), shown(item.initial), shown(item.unit)});
        }
        return values;
    }

    ParameterMatch match(std::size_t parameter, std::string_view text) override {
        check(parameter < parameters.size(), "Invalid inspected parameter");
        Question question{};
        question.match = 1;
        question.parameter = static_cast<U32>(parameter);
        if (text.size() >= question.text.size()) throw Error(ErrorCode::limit, "The parameter text is too long");
        put_text(question.text, text);
        const auto answer = ask(question);
        if (answer->refused) {
            const std::string reason(read_text(answer->reason));
            // A cut or malformed message still tells the client that the text was refused.
            const bool printable = std::ranges::all_of(reason, [](char c) { return static_cast<unsigned char>(c) >= 0x20 && c != 0x7f; });
            throw Error(ErrorCode::invalid, printable && juce::CharPointer_UTF8::isValidString(reason.c_str(), static_cast<int>(reason.size()))
                ? reason : "No value of this parameter shows that text");
        }
        check(answer->count == 1, "Invalid plug-in value");
        return {value(parameters[parameter], answer->displays[0].value), shown(answer->displays[0].text)};
    }

private:
    static ParameterValue value(const ParameterDescriptor& descriptor, Value encoded) {
        const auto decoded = decode(encoded);
        validate_parameter(descriptor, decoded);
        return decoded;
    }

    std::unique_ptr<Answer> ask(Question question) {
        const auto sequence = peer.sequence;
        const auto slot = static_cast<unsigned>(sequence % 2);
        question.head = header<Question>(Kind::inspect, sequence);
        peer.view.data->question = question;
        Request request{};
        peer.submit(request, slot, Kind::inspect);
        check(peer.wait(slot, 10'000) == WAIT_OBJECT_0, "The plug-in did not report its values");
        auto answer = std::make_unique<Answer>(peer.view.data->answer);
        check(framed(*answer, Kind::inspected, sequence) && answer->count <= answer->displays.size() && answer->refused <= 1,
              "Invalid plug-in values");
        return answer;
    }

    std::span<const ParameterDescriptor> parameters;
    Peer peer;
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

std::shared_ptr<LockedBinary> pin_binary(const PluginTarget& target) {
    return prepare_on_worker([&] {
        return std::make_shared<LockedBinary>(juce::File(juce::String::fromUTF8(target.binary.empty() ? target.path.c_str() : target.binary.c_str())));
    });
}

std::unique_ptr<Description> describe_remote(const PluginTarget& target) {
    return prepare_on_worker([&] {
        Peer peer(target, DeviceState{target.type, 1}, ProcessorSetup{48000, 256, 2, false}, true);
        auto result = std::make_unique<Description>(peer.view.data->description);
        check(framed(*result, Kind::describe, 1) && result->editor <= 1 &&
              result->count == peer.ready.parameters && result->count <= result->fields.size(),
              "Invalid plug-in metadata");
        return result;
    });
}

std::unique_ptr<RetainedProcessor> remote_processor(const PluginTarget& target, const DeviceState& state,
        ProcessorSetup setup, std::span<const ParameterDescriptor> parameters,
        std::function<void(const DeviceState&)> validate) {
    if (setup.rate < 8000 || setup.rate > 384000 || !setup.max_block ||
        setup.max_block > frames_limit || setup.channels != 2)
        throw Error(ErrorCode::invalid, "Invalid plug-in setup");
    return prepare_on_worker([&] {
        validate(state);
        return std::make_unique<RemoteProcessor>(target, state, setup, parameters, std::move(validate));
    });
}

std::unique_ptr<DeviceInspector> remote_inspector(const PluginTarget& target, const DeviceState& state,
        std::span<const ParameterDescriptor> parameters, const std::function<void(const DeviceState&)>& validate) {
    validate(state);
    return std::make_unique<RemoteInspector>(target, state, parameters);
}

int run_child_process(const juce::StringArray& args, const BinaryResolver& resolve_binary, const LocalLoader& loader) noexcept {
    try {
        const bool window = args[0].contains("editor-child");
        check(args.size() == (window ? 8 : 7), "invalid handle list");
        const auto inherited = [&](int index) {
            return reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(args[index].getLargeIntValue()));
        };
        View view(inherited(2));
        const HANDLE request[]{inherited(3), inherited(4)};
        const HANDLE reply[]{inherited(5), inherited(6)};
        const auto s = std::make_unique<Start>(view.data->start);
        check(valid(*s) && s->child == GetCurrentProcessId() && parent_matches(s->parent), "invalid start");
        check(args[0].endsWith("isolation-probe-child") || window == (s->editor != 0), "Invalid plug-in role");
        check(juce::File::isAbsolutePath(args[1]), "Invalid plug-in path");
        const juce::File path(args[1]);
        const LockedBinary binary(resolve_binary(path));
        check(std::equal(binary.digest.begin(), binary.digest.end(), s->preset.begin()), "binary changed");
        const auto plugin = loader(*s, path, binary);
        check(plugin != nullptr, "Plug-in class unavailable");
        if (s->admission) {
            write_description(view.data->description, *plugin);
            view.data->ready = {header<Ready>(Kind::ready, 1), s->instrument ? 0u : 2u, 2,
                                static_cast<U32>(plugin->parameters.size()), 0, 0};
            check(SetEvent(reply[0]) != 0, "Admission signal failed");
            return 0;
        }
        DeviceState state{plugin->type, 1};
        state.opaque = std::vector<std::uint8_t>(s->preset.begin(), s->preset.begin() + s->preset_bytes);
        const auto count = view.data->override_count;
        check(count <= device_max_parameters, "Too many plug-in overrides");
        for (U32 i = 0; i < count; ++i) {
            const auto item = view.data->overrides[i];
            state.parameters.push_back({std::string(read_text(item.id)), decode(item.value)});
        }
        state = plugin->effective(state);
        if (window) {
            check(plugin->run_window != nullptr, "Editor unavailable");
            return plugin->run_window(*s, state, *view.data, inherited(7), request[0], reply[0]);
        }
        if (s->editor) {
            check(plugin->probe_editor && plugin->probe_editor(state), "Editor creation failed");
            return 0;
        }
        if (s->inspect) {
            const auto inspector = plugin->create_inspector(state);
            view.data->ready = {header<Ready>(Kind::ready, 1), s->instrument ? 0u : 2u, 2,
                                static_cast<U32>(plugin->parameters.size()), 0, 0};
            check(SetEvent(reply[0]) != 0, "Inspection signal failed");
            for (U64 sequence = 2;; ++sequence) {
                const auto slot = sequence % 2;
                wait_request(request[slot]);
                const auto incoming = view.data->requests[slot];
                if (framed(incoming, Kind::stop, sequence)) return 0;
                check(framed(incoming, Kind::inspect, sequence), "bad request");
                const auto question = view.data->question;
                answer_question(view.data->answer, question, *inspector, plugin->parameters.size(), sequence);
                check(SetEvent(reply[slot]) != 0, "Inspection signal failed");
            }
        }
        auto instance = plugin->create_processor(state, {s->rate, s->block, 2, s->offline != 0});
        const auto timing = instance->activate();
        const Ready ready{header<Ready>(Kind::ready, 1), s->instrument ? 0u : 2u, 2,
                          static_cast<U32>(plugin->parameters.size()), timing.latency, timing.tail};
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
                check(valid_device_id(key) && instance->deliver(key, decode(update.value)), "Plug-in automation rejected");
            }
            for (U32 i = 0; i < r.count; ++i) {
                const auto& e = r.events[i];
                events[i] = {e.offset, e.pitch, e.velocity, e.occurrence, (e.flags & 1) != 0, static_cast<ProcessorEventKind>(e.flags >> 1)};
            }
            Result output{header<Result>(Kind::result, sequence), r.frames, 0, 0, r.pcm};
            if (r.reset) instance->reset();
            ProcessorContext time{r.frame, {r.tick}, r.tempo, r.numerator, r.denominator, r.loop != 0};
            time.parameters = std::span<const ProcessorParameter>(r.parameters.data(), r.parameter_count);
            instance->process(time, {events.data(), r.count}, {output.pcm.left.data(), r.frames},
                              {output.pcm.right.data(), r.frames});
            output.timing_changed = instance->timing_changed();
            view.data->results[slot] = output;
            view.data->results[slot].completed = now();
            check(SetEvent(reply[slot]) != 0, "result signal");
        }
        instance->deactivate();
        return 0;
    } catch (const Error& e) {
        return e.code == ErrorCode::limit ? limit_exit : 1;
    } catch (...) { return 1; }
}
} // namespace kj::hosting
