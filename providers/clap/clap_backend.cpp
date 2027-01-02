#include "clap_internal.hpp"
#include "clap_library.hpp"
#include <kj/display_text.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace kj::clap {
ParameterValue native_value(const ClapParam& param, double value) {
    const auto kind = param.kind;
    if (kind == ParameterKind::boolean) return value >= 0.5;
    if (kind == ParameterKind::integer || kind == ParameterKind::choice)
        return static_cast<std::int32_t>(std::lround(value));
    return value;
}

double plugin_value(const ClapParam& param, const ParameterValue& value) {
    return std::visit([&](auto item) {
        if constexpr (std::is_same_v<decltype(item), bool>) return item ? 1.0 : 0.0;
        else return static_cast<double>(item);
    }, value);
}

double initial_plugin_value(const ClapParam& param) { return plugin_value(param, param.initial); }

namespace {
struct StateStream {
    std::vector<std::uint8_t> bytes;
    std::size_t limit{state_max_payload};
    bool overflow{};
};

std::int64_t CLAP_ABI state_write(const clap_ostream_t* stream, const void* buffer, std::uint64_t size) {
    auto* out = static_cast<StateStream*>(stream->ctx);
    if (!out || !buffer) return -1;
    if (size > out->limit || out->bytes.size() > out->limit - size) {
        out->overflow = true;
        return -1;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(buffer);
    out->bytes.insert(out->bytes.end(), bytes, bytes + size);
    return static_cast<std::int64_t>(size);
}

struct ReadStream {
    std::span<const std::uint8_t> bytes;
    std::size_t position{};
};

std::int64_t CLAP_ABI state_read(const clap_istream_t* stream, void* buffer, std::uint64_t size) {
    auto* in = static_cast<ReadStream*>(stream->ctx);
    if (!in || !buffer) return -1;
    if (in->position >= in->bytes.size()) return 0;
    const auto count = std::min<std::size_t>({static_cast<std::size_t>(size), in->bytes.size() - in->position, 1024 * 1024});
    std::memcpy(buffer, in->bytes.data() + in->position, count);
    in->position += count;
    return static_cast<std::int64_t>(count);
}
} // namespace

DeviceState capture_state(const ClapOwner& owner) {
    const auto* state = owner.plugin.state();
    if (!state || !state->save) throw Error(ErrorCode::invalid, "The CLAP plug-in has no state extension");
    StateStream bytes;
    clap_ostream_t stream{&bytes, &state_write};
    const bool saved = state->save(&owner.plugin.plugin(), &stream);
    if (bytes.overflow) throw Error(ErrorCode::limit, "The CLAP plug-in state exceeds the bounded preset size");
    if (!saved) throw Error(ErrorCode::invalid, "The CLAP plug-in could not save its state");
    DeviceState result{owner.type, 1};
    result.opaque = wrap_clap_state(owner.digest, bytes.bytes);
    validate_device_state(result);
    return result;
}

void validate_parameters_against(const ClapOwner& owner, const DeviceState& state) {
    if (state.type != owner.type) throw Error(ErrorCode::invalid, "CLAP device identity changed");
    if (state.parameters.size() > device_max_parameters) throw Error(ErrorCode::limit, "Too many CLAP parameter overrides");
    for (const auto& entry : state.parameters) {
        const auto found = std::ranges::find(owner.descriptors, entry.id, &ParameterDescriptor::id);
        if (found == owner.descriptors.end()) throw Error(ErrorCode::invalid, "Unknown CLAP parameter override");
        validate_parameter(*found, entry.value);
    }
}

void validate_state(const ClapOwner& owner, const DeviceState& state) {
    validate_device_state(state);
    validate_parameters_against(owner, state);
    validate_clap_state(state.opaque.view(), owner.digest);
}

namespace {
struct EmptyOutput {
    static bool CLAP_ABI push(const clap_output_events_t*, const clap_event_header_t*) { return true; }
};
struct EmptyInput {
    static std::uint32_t CLAP_ABI size(const clap_input_events_t*) { return 0; }
    static const clap_event_header_t* CLAP_ABI get(const clap_input_events_t*, std::uint32_t) { return nullptr; }
};
} // namespace

void restore_state(ClapOwner& owner, const DeviceState& state) {
    validate_state(owner, state);
    const auto payload = validate_clap_state(state.opaque.view(), owner.digest);
    const auto* state_ext = owner.plugin.state();
    if (!state_ext || !state_ext->load) throw Error(ErrorCode::invalid, "The CLAP plug-in has no state extension");
    ReadStream reader{payload, 0};
    clap_istream_t stream{&reader, &state_read};
    if (!state_ext->load(&owner.plugin.plugin(), &stream))
        throw Error(ErrorCode::format, "The CLAP plug-in rejected its saved state");
    if (state.parameters.empty()) return;
    const auto* params_ext = owner.plugin.params();
    if (!params_ext || !params_ext->flush) throw Error(ErrorCode::format, "CLAP parameter metadata changed");
    std::vector<clap_event_param_value_t> events;
    events.reserve(state.parameters.size());
    for (const auto& entry : state.parameters) {
        const auto found = owner.index.find(entry.id);
        if (found == owner.index.end()) throw Error(ErrorCode::format, "CLAP parameter unavailable during restoration");
        const auto& param = owner.params[found->second];
        clap_event_param_value_t event{};
        event.header.size = sizeof(event);
        event.header.time = 0;
        event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        event.header.type = CLAP_EVENT_PARAM_VALUE;
        event.header.flags = 0;
        event.param_id = param.clap_id;
        event.cookie = param.cookie;
        event.note_id = -1;
        event.port_index = -1;
        event.channel = -1;
        event.key = -1;
        event.value = plugin_value(param, entry.value);
        events.push_back(event);
    }
    struct Input {
        std::span<clap_event_param_value_t> events;
        static std::uint32_t CLAP_ABI size(const clap_input_events_t* list) {
            return static_cast<std::uint32_t>(static_cast<const Input*>(list->ctx)->events.size());
        }
        static const clap_event_header_t* CLAP_ABI get(const clap_input_events_t* list, std::uint32_t index) {
            const auto* self = static_cast<const Input*>(list->ctx);
            return &self->events[index].header;
        }
    } input{events};
    clap_input_events_t in{&input, &Input::size, &Input::get};
    clap_output_events_t out{nullptr, &EmptyOutput::push};
    params_ext->flush(&owner.plugin.plugin(), &in, &out);
}

void apply_parameter(ClapOwner& owner, std::string_view id, const ParameterValue& value) {
    const auto found = owner.index.find(id);
    if (found == owner.index.end()) throw Error(ErrorCode::invalid, "Unknown CLAP parameter");
    const auto index = found->second;
    validate_parameter(owner.descriptors[index], value);
    const auto& param = owner.params[index];
    const auto* params_ext = owner.plugin.params();
    if (!params_ext || !params_ext->flush) throw Error(ErrorCode::format, "CLAP parameter metadata changed");
    clap_event_param_value_t event{};
    event.header.size = sizeof(event);
    event.header.time = 0;
    event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    event.header.type = CLAP_EVENT_PARAM_VALUE;
    event.param_id = param.clap_id;
    event.cookie = param.cookie;
    event.note_id = -1;
    event.port_index = -1;
    event.channel = -1;
    event.key = -1;
    event.value = plugin_value(param, value);
    struct Input {
        clap_event_param_value_t* event;
        static std::uint32_t CLAP_ABI size(const clap_input_events_t* list) {
            return static_cast<const Input*>(list->ctx)->event ? 1u : 0u;
        }
        static const clap_event_header_t* CLAP_ABI get(const clap_input_events_t* list, std::uint32_t at) {
            const auto* self = static_cast<const Input*>(list->ctx);
            return at == 0 && self->event ? &self->event->header : nullptr;
        }
    } input{&event};
    clap_input_events_t in{&input, &Input::size, &Input::get};
    clap_output_events_t out{nullptr, &EmptyOutput::push};
    params_ext->flush(&owner.plugin.plugin(), &in, &out);
}

void build_parameters(ClapOwner& owner) {
    const auto& plugin = owner.plugin.plugin();
    const auto* ext = owner.plugin.params();
    const auto hosted = ext ? ext->count(&plugin) : 0u;
    if (hosted > 8192) throw Error(ErrorCode::limit, "This plug-in exposes more than 8192 hosted parameters");
    owner.params.clear();
    owner.params.reserve(device_max_descriptors);
    owner.index.clear();
    std::vector<clap_id> ids;
    ids.reserve(hosted);
    for (std::uint32_t index = 0; ext && index < hosted; ++index) {
        clap_param_info_t info{};
        if (!ext->get_info(&plugin, index, &info))
            throw Error(ErrorCode::format, "CLAP parameter information is unavailable");
        if (std::ranges::find(ids, info.id) != ids.end())
            throw Error(ErrorCode::invalid, "CLAP parameter IDs are duplicated");
        ids.push_back(info.id);
        const auto flags = info.flags;
        if ((flags & (CLAP_PARAM_IS_HIDDEN | CLAP_PARAM_IS_READONLY)) || !(flags & CLAP_PARAM_IS_AUTOMATABLE))
            continue;
        if (owner.params.size() == device_max_descriptors)
            throw Error(ErrorCode::limit, "This plug-in exceeds 2048 editable automation parameters");
        if (!std::isfinite(info.min_value) || !std::isfinite(info.max_value) || !std::isfinite(info.default_value) ||
            info.min_value > info.max_value || info.default_value < info.min_value || info.default_value > info.max_value)
            throw Error(ErrorCode::invalid, "A CLAP parameter has an invalid range or default");
        ClapParam param;
        param.clap_id = info.id;
        param.id = "p" + std::to_string(info.id);
        if (!valid_device_id(param.id)) throw Error(ErrorCode::invalid, "CLAP parameter has an invalid identity");
        param.label = clean_metadata_name(info.name, param.id);
        param.group = sanitize_metadata_name(info.module);
        param.cookie = info.cookie;
        param.flags = flags;
        const bool stepped = (flags & CLAP_PARAM_IS_STEPPED) != 0;
        if (stepped) {
            if (std::floor(info.min_value) != info.min_value || std::floor(info.max_value) != info.max_value ||
                info.min_value < INT32_MIN || info.max_value > INT32_MAX)
                throw Error(ErrorCode::invalid, "A CLAP stepped parameter has an invalid range");
            const auto low = static_cast<std::int32_t>(info.min_value);
            const auto high = static_cast<std::int32_t>(info.max_value);
            if (low > high) throw Error(ErrorCode::invalid, "A CLAP stepped parameter has an invalid range");
            if (low == 0 && high == 1 && !(flags & CLAP_PARAM_IS_ENUM)) {
                param.kind = ParameterKind::boolean;
                param.minimum = 0;
                param.maximum = 1;
                param.step = 1;
                param.scale = ParameterScale::normalized;
                param.initial = info.default_value >= 0.5;
            } else {
                const auto initial = std::lround(info.default_value);
                if (initial < low || initial > high) throw Error(ErrorCode::invalid, "A CLAP parameter default is out of range");
                param.minimum = low;
                param.maximum = high;
                param.step = 1;
                param.scale = ParameterScale::normalized;
                param.initial = static_cast<std::int32_t>(initial);
                const auto count = static_cast<std::int64_t>(high) - static_cast<std::int64_t>(low) + 1;
                bool labels_ok = count > 0 && count <= 16 && ext->value_to_text;
                if (labels_ok) {
                    param.labels.reserve(static_cast<std::size_t>(count));
                    for (std::int64_t i = 0; i < count; ++i) {
                        char buffer[256]{};
                        if (!ext->value_to_text(&plugin, info.id, static_cast<double>(low + i), buffer, sizeof buffer)) {
                            labels_ok = false;
                            break;
                        }
                        auto label = sanitize_metadata_name(buffer);
                        if (label.empty()) {
                            labels_ok = false;
                            break;
                        }
                        param.labels.push_back(std::move(label));
                    }
                }
                if (labels_ok) param.kind = ParameterKind::choice;
                else {
                    param.labels.clear();
                    param.kind = ParameterKind::integer;
                }
            }
        } else {
            param.kind = ParameterKind::continuous;
            param.minimum = info.min_value;
            param.maximum = info.max_value;
            param.step = 0;
            param.initial = info.default_value;
            if (info.min_value < info.max_value && info.min_value >= -1'000'000 && info.max_value <= 1'000'000)
                param.scale = ParameterScale::linear;
            else param.scale = ParameterScale::normalized;
        }
        owner.params.push_back(std::move(param));
    }
    owner.descriptors.clear();
    owner.descriptors.reserve(owner.params.size());
    for (auto& param : owner.params) {
        param.choices.clear();
        if (param.kind == ParameterKind::choice) {
            const auto first = static_cast<std::int32_t>(std::lround(param.minimum));
            for (std::size_t i = 0; i < param.labels.size(); ++i)
                param.choices.push_back({first + static_cast<std::int32_t>(i), param.labels[i]});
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
        descriptor.automatable = true;
        owner.descriptors.push_back(descriptor);
    }
    // Keys point into stable descriptor strings; the vectors do not change after this point.
    for (std::size_t i = 0; i < owner.descriptors.size(); ++i)
        owner.index.emplace(owner.descriptors[i].id, i);
}

namespace {
class ClapProcessor final : public RetainedProcessor {
public:
    ClapProcessor(std::shared_ptr<ClapOwner> owner, ProcessorSetup setup)
        : owner_(std::move(owner)), setup_(setup) {
        if (setup.rate < 8000 || setup.rate > 384000 || !setup.max_block || setup.max_block > 256 || setup.channels != 2)
            throw Error(ErrorCode::invalid, "Invalid CLAP processor setup");
        const auto count = owner_->params.size();
        pending_values_ = std::make_unique<std::atomic<double>[]>(count);
        pending_present_ = std::make_unique<std::atomic<bool>[]>(count);
        for (std::size_t i = 0; i < count; ++i) {
            pending_values_[i].store(0.0);
            pending_present_[i].store(false);
        }
        work_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        done_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        started_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!work_event_ || !done_event_ || !started_event_)
            throw Error(ErrorCode::io, "Could not create CLAP processing events");
    }
    ~ClapProcessor() override {
        try { deactivate(); } catch (...) {}
        if (work_event_) CloseHandle(work_event_);
        if (done_event_) CloseHandle(done_event_);
        if (started_event_) CloseHandle(started_event_);
    }

    bool deliver(std::string_view id, ParameterValue value) noexcept override {
        const auto found = owner_->index.find(id);
        if (found == owner_->index.end()) return false;
        const auto index = found->second;
        const auto& param = owner_->params[index];
        double native{};
        if (param.kind == ParameterKind::boolean) {
            const auto* boolean = std::get_if<bool>(&value);
            if (!boolean) return false;
            native = *boolean ? 1.0 : 0.0;
        } else if (param.kind == ParameterKind::continuous) {
            const auto* real = std::get_if<double>(&value);
            if (!real || !std::isfinite(*real) || *real < param.minimum || *real > param.maximum) return false;
            native = *real;
        } else {
            const auto* whole = std::get_if<std::int32_t>(&value);
            if (!whole || *whole < param.minimum || *whole > param.maximum) return false;
            if (param.kind == ParameterKind::choice) {
                bool found_choice = false;
                for (const auto& choice : param.choices)
                    if (choice.value == *whole) { found_choice = true; break; }
                if (!found_choice) return false;
            }
            native = static_cast<double>(*whole);
        }
        pending_values_[index].store(native, std::memory_order_relaxed);
        pending_present_[index].store(true, std::memory_order_release);
        return true;
    }

    ProcessorTiming activate() override {
        if (active_) throw Error(ErrorCode::invalid, "CLAP processor is already active");
        owner_->context.reset_requests();
        const auto& plugin = owner_->plugin.plugin();
        if (!plugin.activate ||
            !plugin.activate(&plugin, static_cast<double>(setup_.rate), 1, static_cast<std::uint32_t>(setup_.max_block)))
            throw Error(ErrorCode::invalid, "The CLAP plug-in rejected activation");
        owner_->plugin.mark_active(true);
        active_ = true;
        const auto* latency_ext = owner_->plugin.latency();
        fixed_latency_ = latency_ext && latency_ext->get ? latency_ext->get(&plugin) : 0u;
        const auto limit = owner_->instrument ? ::kj::hosting::frames_limit : ::kj::hosting::insert_delay_limit;
        if (fixed_latency_ > limit) {
            deactivate();
            throw Error(ErrorCode::limit, "The CLAP plug-in latency exceeds the supported bound");
        }
        const auto* tail_ext = owner_->plugin.tail();
        const auto reported_tail = tail_ext && tail_ext->get ? tail_ext->get(&plugin) : 0u;
        if (reported_tail >= static_cast<std::uint32_t>(INT32_MAX))
            fixed_tail_ = static_cast<std::int64_t>(setup_.rate) * 5;
        else if (reported_tail > static_cast<std::uint64_t>(device_max_tail_seconds) * setup_.rate) {
            deactivate();
            throw Error(ErrorCode::limit, "The CLAP plug-in tail exceeds the supported bound");
        } else fixed_tail_ = reported_tail;
        if (const auto* np = owner_->plugin.note_ports(); np && np->get) {
            clap_note_port_info_t info{};
            if (np->get(&plugin, 0, true, &info))
                owner_->clap_notes = (info.supported_dialects & CLAP_NOTE_DIALECT_CLAP) != 0;
        }
        audio_thread_ = std::thread([this] { audio_loop(); });
        if (WaitForSingleObject(started_event_, 5000) != WAIT_OBJECT_0 || start_failed_) {
            stop_audio();
            deactivate();
            throw Error(ErrorCode::invalid, "The CLAP plug-in could not start processing");
        }
        return {fixed_latency_, fixed_tail_};
    }

    void reset() noexcept override { reset_pending_.store(true); }
    void clear() override { clear_pending_.store(true); }
    // (reset releases held notes; clear resets DSP history)
    bool timing_changed() const noexcept override {
        const auto& plugin = owner_->plugin.plugin();
        const auto* latency_ext = owner_->plugin.latency();
        const auto now = latency_ext && latency_ext->get ? latency_ext->get(&plugin) : 0u;
        return now != fixed_latency_;
    }
    bool processing_failed() const noexcept override { return failed_.load(); }
    void process(ProcessorContext context, std::span<const ProcessorEvent> events,
                 std::span<float> left, std::span<float> right) noexcept override {
        if (!audio_thread_.joinable() || !active_) {
            std::ranges::fill(left, 0.f);
            std::ranges::fill(right, 0.f);
            return;
        }
        context_ = context;
        events_ = events;
        left_ = left;
        right_ = right;
        SetEvent(work_event_);
        WaitForSingleObject(done_event_, INFINITE);
    }
    void deactivate() noexcept override {
        if (!active_) return;
        stop_audio();
        const auto& plugin = owner_->plugin.plugin();
        if (plugin.deactivate) plugin.deactivate(&plugin);
        owner_->plugin.mark_active(false);
        active_ = false;
        held_.fill(0);
    }
    DeviceState capture() const override {
        if (!active_) throw Error(ErrorCode::invalid, "CLAP processor is not active");
        const auto state = capture_state(*owner_);
        validate_state(*owner_, state);
        return state;
    }

private:
    void stop_audio() noexcept {
        if (!audio_thread_.joinable()) return;
        quit_.store(true, std::memory_order_release);
        SetEvent(work_event_);
        audio_thread_.join();
        quit_.store(false, std::memory_order_release);
        processing_started_ = false;
    }
    struct alignas(16) EventSlot {
        std::array<std::uint8_t, 128> bytes{};
    };
    static constexpr std::size_t max_host_events = ::kj::hosting::event_limit * 2;
    static constexpr std::size_t max_events =
        ::kj::hosting::parameter_point_limit + device_max_descriptors + 128 + max_host_events;
    static_assert(sizeof(clap_event_param_value_t) <= 128 && sizeof(clap_event_note_t) <= 128 &&
                  sizeof(clap_event_midi_t) <= 128);
    template<class T>
    T* new_event() noexcept {
        if (event_total_ >= event_slots_.size()) return nullptr;
        auto& slot = event_slots_[event_total_++];
        slot.bytes.fill(0);
        return reinterpret_cast<T*>(slot.bytes.data());
    }
    template<class T>
    T* new_host_event() noexcept {
        if (host_total_ >= host_slots_.size()) return nullptr;
        auto& slot = host_slots_[host_total_++];
        slot.bytes.fill(0);
        return reinterpret_cast<T*>(slot.bytes.data());
    }
    bool append_slot(const EventSlot& source) noexcept {
        if (event_total_ >= event_slots_.size()) return false;
        event_slots_[event_total_++] = source;
        return true;
    }
    void audio_loop() noexcept {
        owner_->context.audio_thread.store(GetCurrentThreadId(), std::memory_order_release);
        if (!setup_.offline) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        const auto& plugin = owner_->plugin.plugin();
        if (!plugin.start_processing || !plugin.start_processing(&plugin)) {
            start_failed_ = true;
            SetEvent(started_event_);
            owner_->context.audio_thread.store(0, std::memory_order_release);
            return;
        }
        processing_started_ = true;
        SetEvent(started_event_);
        while (WaitForSingleObject(work_event_, INFINITE) == WAIT_OBJECT_0) {
            if (quit_.load(std::memory_order_acquire)) break;
            run_block();
            SetEvent(done_event_);
        }
        if (plugin.stop_processing) plugin.stop_processing(&plugin);
        owner_->context.audio_thread.store(0, std::memory_order_release);
    }
    clap_event_transport_t make_transport(const ProcessorContext& context) noexcept {
        clap_event_transport_t t{};
        t.header.size = sizeof(t);
        t.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        t.header.type = CLAP_EVENT_TRANSPORT;
        t.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE |
                  CLAP_TRANSPORT_HAS_SECONDS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE |
                  CLAP_TRANSPORT_IS_PLAYING | (context.looping ? CLAP_TRANSPORT_IS_LOOP_ACTIVE : 0u);
        const auto beats = static_cast<double>(context.tick.value) / static_cast<double>(ticks_per_quarter);
        const auto seconds = static_cast<double>(context.frame) / setup_.rate;
        const auto clamp = [](long double value) {
            if (value >= static_cast<long double>(INT64_MAX)) return static_cast<std::int64_t>(INT64_MAX);
            if (value <= static_cast<long double>(INT64_MIN)) return static_cast<std::int64_t>(INT64_MIN);
            return static_cast<std::int64_t>(std::llround(value));
        };
        t.song_pos_beats = clamp(beats * static_cast<long double>(CLAP_BEATTIME_FACTOR));
        t.song_pos_seconds = clamp(seconds * static_cast<long double>(CLAP_SECTIME_FACTOR));
        t.tempo = context.milli_bpm / 1000.0;
        t.tempo_inc = 0;
        t.tsig_num = static_cast<std::uint16_t>(context.numerator);
        t.tsig_denom = static_cast<std::uint16_t>(context.denominator);
        const auto bar_quarters = context.denominator ? static_cast<double>(context.numerator) * 4.0 / context.denominator : 4.0;
        if (bar_quarters > 0) {
            const auto bar = std::floor(beats / bar_quarters);
            t.bar_number = static_cast<std::int32_t>(bar);
            t.bar_start = clamp(bar * bar_quarters * static_cast<long double>(CLAP_BEATTIME_FACTOR));
        }
        return t;
    }
    void add_midi(std::uint32_t offset, std::uint8_t a, std::uint8_t b, std::uint8_t c) noexcept {
        auto* event = new_host_event<clap_event_midi_t>();
        if (!event) return;
        event->header.size = sizeof(*event);
        event->header.time = offset;
        event->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        event->header.type = CLAP_EVENT_MIDI;
        event->port_index = 0;
        event->data[0] = a;
        event->data[1] = b;
        event->data[2] = c;
    }
    void add_note(std::uint32_t offset, bool on, std::uint32_t key, std::uint32_t velocity) noexcept {
        if (owner_->clap_notes) {
            auto* event = new_host_event<clap_event_note_t>();
            if (!event) return;
            event->header.size = sizeof(*event);
            event->header.time = offset;
            event->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            event->header.type = on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF;
            event->note_id = static_cast<std::int32_t>(key);
            event->port_index = 0;
            event->channel = 0;
            event->key = static_cast<std::int16_t>(key);
            event->velocity = on ? velocity / 127.0 : 0.0;
        } else {
            add_midi(offset, on ? 0x90 : 0x80, static_cast<std::uint8_t>(key),
                     static_cast<std::uint8_t>(on ? velocity : 0));
        }
    }
    void add_release_note(std::uint32_t key) noexcept {
        if (owner_->clap_notes) {
            auto* event = new_event<clap_event_note_t>();
            if (!event) return;
            event->header.size = sizeof(*event);
            event->header.time = 0;
            event->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            event->header.type = CLAP_EVENT_NOTE_OFF;
            event->note_id = static_cast<std::int32_t>(key);
            event->port_index = 0;
            event->channel = 0;
            event->key = static_cast<std::int16_t>(key);
            event->velocity = 0.0;
        } else {
            auto* event = new_event<clap_event_midi_t>();
            if (!event) return;
            event->header.size = sizeof(*event);
            event->header.time = 0;
            event->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            event->header.type = CLAP_EVENT_MIDI;
            event->port_index = 0;
            event->data[0] = 0x80;
            event->data[1] = static_cast<std::uint8_t>(key);
            event->data[2] = 0;
        }
    }
    void run_block() noexcept {
        const auto& plugin_ref = owner_->plugin.plugin();
        const auto* params_ext = owner_->plugin.params();
        const auto frames = static_cast<std::uint32_t>(left_.size());
        event_total_ = 0;
        host_total_ = 0;
        const bool clear_now = clear_pending_.exchange(false);
        const bool reset_now = reset_pending_.exchange(false);
        if (clear_now || reset_now) {
            if (plugin_ref.reset) plugin_ref.reset(&plugin_ref);
        }
        if (clear_now) held_.fill(0);
        for (std::size_t i = 0; i < owner_->params.size(); ++i) {
            if (!pending_present_[i].exchange(false, std::memory_order_acquire)) continue;
            const auto& param = owner_->params[i];
            auto* event = new_event<clap_event_param_value_t>();
            if (!event) break;
            event->header.size = sizeof(*event);
            event->header.time = 0;
            event->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            event->header.type = CLAP_EVENT_PARAM_VALUE;
            event->param_id = param.clap_id;
            event->cookie = param.cookie;
            event->note_id = -1;
            event->port_index = -1;
            event->channel = -1;
            event->key = -1;
            event->value = pending_values_[i].load(std::memory_order_relaxed);
        }
        if (reset_now) {
            for (std::uint32_t key = 0; key < 128; ++key)
                if (held_[key]) { add_release_note(key); held_[key] = 0; }
        }
        for (const auto& event : events_) {
            if (event.kind == ProcessorEventKind::note) {
                const auto key = std::min<std::uint32_t>(event.pitch, 127u);
                if (event.on) {
                    if (held_[key]) add_note(event.offset, false, key, 0);
                    held_[key] = 1;
                    add_note(event.offset, true, key, event.velocity);
                } else if (held_[key]) {
                    held_[key] = 0;
                    add_note(event.offset, false, key, 0);
                }
            } else if (event.kind == ProcessorEventKind::controller) {
                add_midi(event.offset, 0xb0, static_cast<std::uint8_t>(event.pitch & 0x7f),
                         static_cast<std::uint8_t>(event.velocity & 0x7f));
            } else if (event.kind == ProcessorEventKind::pitch_bend) {
                add_midi(event.offset, 0xe0, static_cast<std::uint8_t>(event.velocity & 0x7f),
                         static_cast<std::uint8_t>((event.velocity >> 7) & 0x7f));
            } else if (event.kind == ProcessorEventKind::pressure) {
                add_midi(event.offset, 0xd0, static_cast<std::uint8_t>(event.velocity & 0x7f), 0);
            }
        }
        std::size_t point_index = 0;
        std::size_t host_index = 0;
        const auto point_count = context_.parameters.size();
        while (point_index < point_count || host_index < host_total_) {
            bool take_point = host_index >= host_total_;
            if (point_index < point_count && host_index < host_total_) {
                const auto* header =
                    reinterpret_cast<const clap_event_header_t*>(host_slots_[host_index].bytes.data());
                take_point = context_.parameters[point_index].offset <= header->time;
            }
            if (take_point) {
                const auto point = context_.parameters[point_index++];
                if (point.index >= owner_->params.size() || !std::isfinite(point.value)) continue;
                const auto& param = owner_->params[point.index];
                auto* event = new_event<clap_event_param_value_t>();
                if (!event) break;
                event->header.size = sizeof(*event);
                event->header.time = point.offset;
                event->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                event->header.type = CLAP_EVENT_PARAM_VALUE;
                event->param_id = param.clap_id;
                event->cookie = param.cookie;
                event->note_id = -1;
                event->port_index = -1;
                event->channel = -1;
                event->key = -1;
                event->value = std::clamp(point.value, param.minimum, param.maximum);
            } else if (!append_slot(host_slots_[host_index++])) {
                break;
            }
        }
        input_list_.ctx = this;
        input_list_.size = &ClapProcessor::input_size;
        input_list_.get = &ClapProcessor::input_get;
        output_list_.ctx = this;
        output_list_.try_push = &ClapProcessor::output_push;
        output_count_ = 0;
        transport_ = make_transport(context_);
        input_audio_channels_[0] = input_left_.data();
        input_audio_channels_[1] = input_right_.data();
        if (!owner_->instrument) {
            std::ranges::copy(left_, input_left_.begin());
            std::ranges::copy(right_, input_right_.begin());
        }
        std::ranges::fill(left_, 0.f);
        std::ranges::fill(right_, 0.f);
        output_audio_channels_[0] = left_.data();
        output_audio_channels_[1] = right_.data();
        clap_audio_buffer_t input_buffer{};
        input_buffer.data32 = input_audio_channels_.data();
        input_buffer.channel_count = 2;
        clap_audio_buffer_t output_buffer{};
        output_buffer.data32 = output_audio_channels_.data();
        output_buffer.channel_count = 2;
        clap_process_t process{};
        process.steady_time = static_cast<std::int64_t>(context_.frame);
        process.frames_count = frames;
        process.transport = &transport_;
        process.audio_inputs = owner_->instrument ? nullptr : &input_buffer;
        process.audio_inputs_count = owner_->instrument ? 0u : 1u;
        process.audio_outputs = &output_buffer;
        process.audio_outputs_count = 1;
        process.in_events = &input_list_;
        process.out_events = &output_list_;
        const auto status = plugin_ref.process ? plugin_ref.process(&plugin_ref, &process) : CLAP_PROCESS_ERROR;
        if (status == CLAP_PROCESS_ERROR) {
            std::ranges::fill(left_, 0.f);
            std::ranges::fill(right_, 0.f);
            failed_.store(true);
        }
        if (params_ext && params_ext->flush && owner_->context.param_flush.exchange(false, std::memory_order_acq_rel)) {
            clap_input_events_t empty_in{nullptr, &EmptyInput::size, &EmptyInput::get};
            clap_output_events_t empty_out{nullptr, &EmptyOutput::push};
            params_ext->flush(&plugin_ref, &empty_in, &empty_out);
        }
    }
    static std::uint32_t CLAP_ABI input_size(const clap_input_events_t* list) {
        return static_cast<std::uint32_t>(static_cast<const ClapProcessor*>(list->ctx)->event_total_);
    }
    static const clap_event_header_t* CLAP_ABI input_get(const clap_input_events_t* list, std::uint32_t index) {
        const auto* self = static_cast<const ClapProcessor*>(list->ctx);
        return index < self->event_total_
            ? reinterpret_cast<const clap_event_header_t*>(self->event_slots_[index].bytes.data()) : nullptr;
    }
    static bool CLAP_ABI output_push(const clap_output_events_t* list, const clap_event_header_t* event) {
        auto* self = static_cast<ClapProcessor*>(list->ctx);
        if (!event || event->size > 128 || self->output_count_ >= self->output_events_.size()) return false;
        auto& slot = self->output_events_[self->output_count_++];
        std::memcpy(slot.data(), event, event->size);
        self->output_sizes_[self->output_count_ - 1] = event->size;
        if (self->owner_->context.output_event) self->owner_->context.output_event(*event);
        return true;
    }

    std::shared_ptr<ClapOwner> owner_;
    ProcessorSetup setup_;
    std::unique_ptr<std::atomic<double>[]> pending_values_;
    std::unique_ptr<std::atomic<bool>[]> pending_present_;
    mutable std::thread audio_thread_;
    mutable HANDLE work_event_{}, done_event_{}, started_event_{};
    mutable std::atomic<bool> quit_{}, reset_pending_{}, clear_pending_{}, failed_{};
    mutable bool start_failed_{}, processing_started_{}, active_{};
    mutable std::uint32_t fixed_latency_{};
    mutable std::int64_t fixed_tail_{};
    ProcessorContext context_{};
    std::span<const ProcessorEvent> events_;
    std::span<float> left_, right_;
    std::array<unsigned, 128> held_{};
    std::array<float, ::kj::hosting::frames_limit> input_left_{}, input_right_{};
    std::array<float*, 2> input_audio_channels_{}, output_audio_channels_{};
    clap_event_transport_t transport_{};
    std::array<EventSlot, max_events> event_slots_{};
    std::array<EventSlot, max_host_events> host_slots_{};
    std::size_t event_total_{}, host_total_{};
    std::array<std::array<std::uint8_t, 128>, 256> output_events_{};
    std::array<std::uint32_t, 256> output_sizes_{};
    std::uint32_t output_count_{};
    clap_input_events_t input_list_{};
    clap_output_events_t output_list_{};
};

class ClapInspector final : public DeviceInspector {
public:
    ClapInspector(std::shared_ptr<ClapOwner> owner, const DeviceState& state) : owner_(std::move(owner)) {
        restore_state(*owner_, state);
    }
    std::vector<ParameterDisplay> read() override {
        const auto& plugin = owner_->plugin.plugin();
        const auto* ext = owner_->plugin.params();
        if (!ext) throw Error(ErrorCode::format, "The CLAP plug-in has no parameters extension");
        std::vector<ParameterDisplay> result;
        result.reserve(owner_->params.size());
        for (const auto& param : owner_->params) {
            double value{};
            if (!ext->get_value(&plugin, param.clap_id, &value) || !std::isfinite(value))
                throw Error(ErrorCode::format, "Invalid CLAP parameter value");
            auto decoded = native_value(param, value);
            const auto found = std::ranges::find(owner_->descriptors, param.id, &ParameterDescriptor::id);
            if (found != owner_->descriptors.end()) validate_parameter(*found, decoded);
            const auto text = shown(ext, plugin, param.clap_id, value);
            const auto initial = shown(ext, plugin, param.clap_id, initial_plugin_value(param));
            result.push_back({std::move(decoded), text, initial, param.unit});
        }
        return result;
    }
    ParameterMatch match(std::size_t parameter, std::string_view wanted) override {
        if (parameter >= owner_->params.size()) throw Error(ErrorCode::invalid, "Invalid inspected parameter");
        const auto& param = owner_->params[parameter];
        const auto& descriptor = owner_->descriptors[parameter];
        const auto& plugin = owner_->plugin.plugin();
        const auto* ext = owner_->plugin.params();
        if (!ext) throw Error(ErrorCode::format, "The CLAP plug-in has no parameters extension");
        DisplayText display;
        display.unit = param.unit;
        display.steps = param.kind == ParameterKind::choice ? static_cast<int>(param.choices.size()) - 1 :
                        param.kind == ParameterKind::integer ? static_cast<int>(std::lround(param.maximum - param.minimum)) :
                        param.kind == ParameterKind::boolean ? 1 : 0;
        display.show = [&](double position) {
            const auto value = scale_value(param.scale, param.minimum, param.maximum, position);
            return shown(ext, plugin, param.clap_id, value);
        };
        display.parse = [&](const std::string& text) -> std::optional<double> {
            if (!ext->text_to_value) return std::nullopt;
            double value{};
            if (!ext->text_to_value(&plugin, param.clap_id, text.c_str(), &value) || !std::isfinite(value))
                return std::nullopt;
            if (value < param.minimum || value > param.maximum) return std::nullopt;
            return scale_position(param.scale, param.minimum, param.maximum, value);
        };
        const auto found = match_display_text(display, wanted);
        const auto value = scale_value(param.scale, param.minimum, param.maximum, found.position);
        const auto decoded = native_value(param, value);
        validate_parameter(descriptor, decoded);
        return {decoded, found.text};
    }

private:
    static std::string shown(const clap_plugin_params_t* ext, const clap_plugin_t& plugin, clap_id id, double value) {
        char buffer[256]{};
        if (!ext || !ext->value_to_text || !ext->value_to_text(&plugin, id, value, buffer, sizeof buffer)) return {};
        std::string text = buffer;
        for (auto& c : text)
            if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) == 0x7f) c = ' ';
        while (!text.empty() && text.back() == ' ') text.pop_back();
        if (text.size() > 64) text.resize(64);
        return text;
    }
    std::shared_ptr<ClapOwner> owner_;
};

std::shared_ptr<::kj::hosting::LocalPlugin> load(const ::kj::hosting::Start& start, const juce::File& path,
                                                 const ::kj::hosting::LockedBinary& binary) {
    using namespace ::kj::hosting;
    if (start.format != static_cast<U32>(PluginFormat::clap))
        throw Error(ErrorCode::invalid, "CLAP child received a non-CLAP plug-in");
    const std::string plugin_id(start.plugin_id.data(), start.plugin_id_bytes);
    auto owner = std::make_shared<ClapOwner>();
    owner->path = path.getFullPathName().toStdString();
    owner->digest = binary.digest;
    owner->plugin_id = plugin_id;
    owner->instrument = start.instrument != 0;
    owner->module = std::make_shared<ClapModule>(owner->path);
    const auto* factory = owner->module->factory();
    const auto count = factory->get_plugin_count(factory);
    if (count > max_module_classes) throw Error(ErrorCode::limit, "Too many classes in CLAP module");
    const clap_plugin_descriptor_t* match{};
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto* descriptor = factory->get_plugin_descriptor(factory, i);
        if (!descriptor || !descriptor->id) continue;
        if (plugin_id != descriptor->id) continue;
        bool instrument = false, effect = false;
        if (descriptor->features) {
            for (std::size_t f = 0; f < 64 && descriptor->features[f]; ++f) {
                if (std::strcmp(descriptor->features[f], CLAP_PLUGIN_FEATURE_INSTRUMENT) == 0) instrument = true;
                else if (std::strcmp(descriptor->features[f], CLAP_PLUGIN_FEATURE_AUDIO_EFFECT) == 0) effect = true;
            }
        }
        if (instrument == effect || instrument != owner->instrument) continue;
        match = descriptor;
        break;
    }
    if (!match) throw Error(ErrorCode::invalid, "CLAP plug-in class unavailable");
    owner->type = clap_device_type(plugin_id);
    owner->name = clean_metadata_name(match->name ? match->name : "", plugin_id);
    owner->context.main_thread = GetCurrentThreadId();
    owner->plugin.create(*factory, owner->context, match->id);
    validate_plugin_surface(owner->plugin, owner->instrument);
    build_parameters(*owner);
    owner->editor = clap_plugin_has_gui(owner->plugin.plugin());
    owner->defaults = capture_state(*owner);
    validate_state(*owner, owner->defaults);
    auto plugin = std::make_shared<LocalPlugin>();
    plugin->type = owner->type;
    plugin->name = owner->name;
    plugin->editor = owner->editor;
    plugin->owner = owner;
    plugin->parameters = owner->descriptors;
    plugin->defaults = owner->defaults;
    plugin->effective = [owner](const DeviceState& state) {
        validate_state(*owner, state);
        return state;
    };
    plugin->validate = [owner](const DeviceState& state) { validate_state(*owner, state); };
    plugin->create_processor = [owner](const DeviceState& state, ProcessorSetup setup) -> std::unique_ptr<RetainedProcessor> {
        restore_state(*owner, state);
        return std::make_unique<ClapProcessor>(owner, setup);
    };
    plugin->create_inspector = [owner](const DeviceState& state) -> std::unique_ptr<DeviceInspector> {
        return std::make_unique<ClapInspector>(owner, state);
    };
    plugin->run_window = [owner](const Start& child_start, const DeviceState& state, Shared& shared, HANDLE mapping,
                                 HANDLE request, HANDLE reply) {
        return run_editor_window(owner, juce::String::fromUTF8(owner->name.c_str()), state, child_start, shared,
                                 mapping, request, reply);
    };
    plugin->probe_editor = [owner](const DeviceState& state) { return probe_clap_editor(*owner, state); };
    return plugin;
}
} // namespace

std::unique_ptr<RetainedProcessor> create_monitor_processor(std::shared_ptr<ClapOwner> owner, ProcessorSetup setup) {
    return std::make_unique<ClapProcessor>(std::move(owner), setup);
}

int processor_child(const juce::StringArray& args) noexcept {
    return ::kj::hosting::run_child_process(args,
        [](const juce::File& path) { return clap_binary_file(path); },
        [](const ::kj::hosting::Start& start, const juce::File& path, const ::kj::hosting::LockedBinary& binary) {
            return load(start, path, binary);
        });
}
} // namespace kj::clap
