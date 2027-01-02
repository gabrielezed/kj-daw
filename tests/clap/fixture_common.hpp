#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <clap/clap.h>
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <string_view>
#include <vector>

namespace kj::clap_fixture {

struct Diagnostics {
    std::uint64_t blocks{}, resets{};
    std::int64_t context_frame{}, tick{};
    std::uint32_t tempo{}, numerator{}, denominator{}, looping{};
    std::uint32_t transport_present{}, transport_flags{};
    double transport_tempo{};
    std::int64_t transport_beats{}, transport_seconds{};
    std::int32_t transport_tsig_num{}, transport_tsig_den{};
    std::uint32_t transport_looping{}, transport_playing{};
    std::int32_t transport_bar_number{};
    std::int64_t transport_bar_start{};
    std::int32_t last_pitch_bend{};
    std::uint64_t last_pitch_bend_frame{};
    std::uint32_t has_pitch_bend{};
    std::int32_t last_pressure{}, last_cc{}, last_cc_number{};
    std::uint64_t last_pressure_frame{}, last_cc_frame{};
    std::uint32_t has_pressure{}, has_cc{};
    std::int32_t last_note_pitch{}, last_note_velocity{};
    std::uint64_t last_note_frame{}, last_note_off_frame{};
    std::uint32_t note_ons{}, note_offs{}, midi_events{}, clap_note_events{};
    std::int32_t last_param_id{};
    double last_param_value{};
    std::uint64_t last_param_frame{};
    std::uint32_t param_events{};
    std::uint32_t thread_failures{};
    std::uint32_t gui_requests{};
    std::uint32_t close_requests{};
    std::uint32_t gui_creates{}, gui_shows{}, gui_hides{}, gui_destroys{};
    std::uint32_t gui_parents{}, gui_transients{}, gui_scales{}, gui_resizes{};
    std::uint32_t gui_click_edits{}, gui_own_changes{};
    std::uint32_t gui_width{}, gui_height{}, gui_floating{};
    Diagnostics();
};
inline Diagnostics::Diagnostics() { std::memset(this, 0, sizeof(Diagnostics)); }

inline const char* const gui_class_name = "KJClapFixtureWindow";

inline bool is_editor_child() {
    static const bool result = [] {
        return std::wcsstr(GetCommandLineW(), L" --clap-editor-child ") != nullptr;
    }();
    return result;
}

inline void editor_fault(const wchar_t* phase) {
    if (!is_editor_child()) return;
    wchar_t target[32]{}, name[128]{};
    const auto length = GetEnvironmentVariableW(L"KJ_TEST_CLAP_EDITOR_PHASE", target, 32);
    if (!length || length >= 32 || std::wcscmp(target + 1, phase) != 0) return;
    const auto size = GetEnvironmentVariableW(L"KJ_TEST_CLAP_EDITOR_EVENT", name, 128);
    if (!size || size >= 128) return;
    const auto event = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
    if (!event) return;
    const auto armed = WaitForSingleObject(event, 0) == WAIT_OBJECT_0;
    if (armed) ResetEvent(event);
    CloseHandle(event);
    if (!armed) return;
    if (*target == L'H') Sleep(INFINITE);
    if (*target == L'C') TerminateProcess(GetCurrentProcess(), 75);
}

inline constexpr char state_magic[8] = {'K', 'J', 'C', 'L', 'A', 'P', 'F', 'X'};
inline constexpr std::uint32_t state_version = 1;

inline std::string module_stem() {
    static const std::string result = [] {
        static const char anchor = 0;
        HMODULE module{};
        std::array<wchar_t, 32768> path{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&anchor), &module) ||
            !GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size())))
            return std::string{};
        std::wstring wide(path.data());
        const auto slash = wide.find_last_of(L"\\/");
        if (slash != std::wstring::npos) wide.erase(0, slash + 1);
        const auto dot = wide.find_last_of(L'.');
        if (dot != std::wstring::npos) wide.erase(dot);
        std::string name;
        for (const auto c : wide) name += c < 0x80 ? static_cast<char>(c) : '?';
        return name;
    }();
    return result;
}

struct ModuleInfo {
    const clap_plugin_descriptor_t* descriptor{};
    bool instrument{};
    std::string stem;
    bool variant(std::string_view part) const {
        return stem.find(part) != std::string::npos;
    }
    bool many() const { return variant("many"); }
    bool mono() const { return variant("mono"); }
    bool latency32() const { return variant("latency32"); }
    bool over_latency() const { return variant("over-latency"); }
    bool over_tail() const { return variant("over-tail"); }
    bool changing_latency() const { return variant("changing-latency"); }
    bool endless_latency() const { return variant("endless-latency"); }
    bool infinite_tail() const { return variant("infinite-tail"); }
    bool tail_delay() const { return variant("tail") && !infinite_tail(); }
    bool wrong_size() const { return variant("wrong-size"); }
    bool refused_state() const { return variant("refused-state"); }
    bool huge_state() const { return variant("huge"); }
    bool no_window() const { return variant("no-window"); }
    bool floating_only() const { return variant("floating-only"); }
    bool hard_realtime() const { return variant("hard-realtime"); }
    bool slow_start() const { return variant("slow-start"); }
    bool crash_start() const { return variant("crash"); }
    bool timeout_start() const { return variant("timeout"); }
    bool malformed_start() const { return variant("malformed"); }
};

inline const ModuleInfo*& active_module() {
    static const ModuleInfo* value{};
    return value;
}

struct ParamSpec {
    clap_id id{};
    std::string name, module;
    clap_param_info_flags flags{};
    double minimum{}, maximum{}, initial{};
    int text_kind{}; // 0 continuous, 1 percent, 2 boolean, 3 hz, 4 enum, 5 macro
    const char* const* enum_labels{};
    int enum_count{};
};

inline void add_param(std::vector<ParamSpec>& specs, clap_id id, std::string name, std::string module,
                      clap_param_info_flags flags, double minimum, double maximum, double initial, int text_kind,
                      const char* const* labels = nullptr, int label_count = 0) {
    ParamSpec p;
    p.id = id;
    p.name = std::move(name);
    p.module = std::move(module);
    p.flags = flags;
    p.minimum = minimum;
    p.maximum = maximum;
    p.initial = initial;
    p.text_kind = text_kind;
    p.enum_labels = labels;
    p.enum_count = label_count;
    specs.push_back(std::move(p));
}

inline constexpr const char* mode_labels[] = {"Sine", "Saw", "Square"};

inline void build_specs(const ModuleInfo& module, std::vector<ParamSpec>& specs) {
    if (module.instrument) {
        add_param(specs, 10, "Level", "Output", CLAP_PARAM_IS_AUTOMATABLE, 0.0, 1.0, 0.25, 1);
        add_param(specs, 11, "Soft", "Output", CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_STEPPED, 0.0, 1.0, 0.0, 2);
        add_param(specs, 12, "Cutoff", "Filter", CLAP_PARAM_IS_AUTOMATABLE, 20.0, 20000.0, 1000.0, 3);
        add_param(specs, 13, "Mode", "Oscillator",
                  CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_ENUM, 0.0, 2.0, 0.0, 4,
                  mode_labels, 3);
    } else {
        add_param(specs, 20, "Gain", "Output", CLAP_PARAM_IS_AUTOMATABLE, 0.0, 1.0, 0.5, 1);
    }
    if (module.many()) {
        for (int i = 0; i < 3000; ++i)
            add_param(specs, 10000 + static_cast<clap_id>(i), "Macro " + std::to_string(i), "Macros",
                      CLAP_PARAM_IS_AUTOMATABLE, 0.0, 1.0, 0.0, 5);
    }
}

inline bool write_all(const clap_ostream_t* stream, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    while (size) {
        const auto n = stream->write(stream, bytes, size);
        if (n <= 0) return false;
        const auto step = static_cast<std::size_t>(n);
        if (step > size) return false;
        bytes += step;
        size -= step;
    }
    return true;
}
inline bool read_all(const clap_istream_t* stream, void* data, std::size_t size) {
    auto* bytes = static_cast<std::uint8_t*>(data);
    while (size) {
        const auto n = stream->read(stream, bytes, size);
        if (n <= 0) return false;
        const auto step = static_cast<std::size_t>(n);
        if (step > size) return false;
        bytes += step;
        size -= step;
    }
    return true;
}

inline bool decode_fixture_state(const std::uint8_t* data, std::size_t bytes, std::vector<double>& params,
                                 float* trim, Diagnostics* diagnostics) {
    if (bytes < 16 || std::memcmp(data, state_magic, 8) != 0) return false;
    std::uint32_t version{}, count{};
    std::memcpy(&version, data + 8, 4);
    std::memcpy(&count, data + 12, 4);
    if (version != state_version) return false;
    const auto needed = 16 + std::size_t{count} * 8 + 4 + sizeof(Diagnostics);
    if (bytes != needed) return false;
    params.resize(count);
    std::size_t at = 16;
    std::memcpy(params.data(), data + at, std::size_t{count} * 8);
    at += std::size_t{count} * 8;
    if (trim) std::memcpy(trim, data + at, 4);
    at += 4;
    if (diagnostics) std::memcpy(diagnostics, data + at, sizeof(Diagnostics));
    return true;
}

class FixturePlugin {
public:
    FixturePlugin(const ModuleInfo& module, const clap_host_t* host)
        : module_(module), host_(host) {
        build_specs(module_, specs_);
        values_.reserve(specs_.size());
        for (const auto& spec : specs_) values_.push_back(spec.initial);
        plugin_.desc = module_.descriptor;
        plugin_.plugin_data = this;
        plugin_.init = &FixturePlugin::init_cb;
        plugin_.destroy = &FixturePlugin::destroy_cb;
        plugin_.activate = &FixturePlugin::activate_cb;
        plugin_.deactivate = &FixturePlugin::deactivate_cb;
        plugin_.start_processing = &FixturePlugin::start_processing_cb;
        plugin_.stop_processing = &FixturePlugin::stop_processing_cb;
        plugin_.reset = &FixturePlugin::reset_cb;
        plugin_.process = &FixturePlugin::process_cb;
        plugin_.get_extension = &FixturePlugin::get_extension_cb;
        plugin_.on_main_thread = &FixturePlugin::on_main_thread_cb;
    }
    ~FixturePlugin() {
        if (crash_event_) CloseHandle(crash_event_);
        if (hang_event_) CloseHandle(hang_event_);
    }
    clap_plugin_t* clap() { return &plugin_; }

private:
    static FixturePlugin& self(const clap_plugin_t* plugin) {
        return *static_cast<FixturePlugin*>(plugin->plugin_data);
    }
    [[noreturn]] void fail(unsigned code) const { TerminateProcess(GetCurrentProcess(), code); }
    void require_main() const {
        if (!thread_check_ || !host_ || !thread_check_->is_main_thread(host_)) fail(90);
    }
    void require_audio() const {
        if (!thread_check_ || !host_ || !thread_check_->is_audio_thread(host_)) fail(91);
    }
    int find_param(clap_id id) const {
        for (std::size_t i = 0; i < specs_.size(); ++i)
            if (specs_[i].id == id) return static_cast<int>(i);
        return -1;
    }
    double value_of(clap_id id, double fallback = 0.0) const {
        const auto index = find_param(id);
        return index < 0 ? fallback : values_[static_cast<std::size_t>(index)];
    }
    static bool CLAP_ABI init_cb(const clap_plugin_t* plugin) {
        auto& p = self(plugin);
        if (!p.host_ || !p.host_->get_extension) p.fail(92);
        p.thread_check_ = static_cast<const clap_host_thread_check_t*>(
            p.host_->get_extension(p.host_, CLAP_EXT_THREAD_CHECK));
        if (!p.thread_check_ || !p.thread_check_->is_main_thread(p.host_)) p.fail(90);
        p.host_latency_ = static_cast<const clap_host_latency_t*>(
            p.host_->get_extension(p.host_, CLAP_EXT_LATENCY));
        p.host_tail_ = static_cast<const clap_host_tail_t*>(
            p.host_->get_extension(p.host_, CLAP_EXT_TAIL));
        p.host_state_ = static_cast<const clap_host_state_t*>(
            p.host_->get_extension(p.host_, CLAP_EXT_STATE));
        p.host_params_ = static_cast<const clap_host_params_t*>(
            p.host_->get_extension(p.host_, CLAP_EXT_PARAMS));
        const auto prefix = GetEnvironmentVariableW(L"KJ_TEST_CLAP_EVENT", nullptr, 0);
        if (prefix > 0 && std::wcsstr(GetCommandLineW(), L" --clap-processor-child ")) {
            std::wstring name(prefix, L'\0');
            GetEnvironmentVariableW(L"KJ_TEST_CLAP_EVENT", name.data(), prefix);
            name.resize(prefix - 1);
            p.crash_event_ = OpenEventW(SYNCHRONIZE, FALSE, (name + L"Crash").c_str());
            p.hang_event_ = OpenEventW(SYNCHRONIZE, FALSE, (name + L"Hang").c_str());
        }
        p.initialized_ = true;
        return true;
    }
    static void CLAP_ABI destroy_cb(const clap_plugin_t* plugin) {
        auto& p = self(plugin);
        p.require_main();
        delete &p;
    }
    static bool CLAP_ABI activate_cb(const clap_plugin_t* plugin, double sample_rate,
                                     std::uint32_t min_frames, std::uint32_t max_frames) {
        auto& p = self(plugin);
        p.require_main();
        if (p.active_ || !std::isfinite(sample_rate) || sample_rate < 8000 || sample_rate > 384000 ||
            !min_frames || !max_frames || max_frames > 256 || min_frames > max_frames)
            return false;
        p.rate_ = sample_rate;
        p.active_ = true;
        p.processing_ = false;
        p.latency_blocks_ = 0;
        const auto latency = p.module_.over_latency() ? (p.module_.instrument ? 4096u : 70'000u)
                            : p.module_.latency32() ? 32u : 0u;
        p.latency_current_.store(latency, std::memory_order_relaxed);
        p.held_.fill(0);
        p.delay_pos_ = 0;
        p.delay_left_.fill(0.f);
        p.delay_right_.fill(0.f);
        p.delay_length_ = p.module_.latency32() ? 32u : (p.module_.tail_delay() || p.module_.infinite_tail()) ? 1000u : 0u;
        return true;
    }
    static void CLAP_ABI deactivate_cb(const clap_plugin_t* plugin) {
        auto& p = self(plugin);
        p.require_main();
        if (!p.active_) p.fail(93);
        p.active_ = false;
        p.processing_ = false;
        p.held_.fill(0);
        p.delay_left_.fill(0.f);
        p.delay_right_.fill(0.f);
        p.delay_pos_ = 0;
    }
    static bool CLAP_ABI start_processing_cb(const clap_plugin_t* plugin) {
        auto& p = self(plugin);
        p.require_audio();
        if (!p.active_ || p.processing_) return false;
        p.processing_ = true;
        return true;
    }
    static void CLAP_ABI stop_processing_cb(const clap_plugin_t* plugin) {
        auto& p = self(plugin);
        p.require_audio();
        p.processing_ = false;
    }
    static void CLAP_ABI reset_cb(const clap_plugin_t* plugin) {
        auto& p = self(plugin);
        p.require_audio();
        if (!p.active_) p.fail(94);
        ++p.diag_.resets;
        p.held_.fill(0);
        p.delay_pos_ = 0;
        p.delay_left_.fill(0.f);
        p.delay_right_.fill(0.f);
    }
    void apply_event(const clap_event_header_t& header, std::int64_t frame) {
        if (header.space_id != CLAP_CORE_EVENT_SPACE_ID) return;
        if (header.type == CLAP_EVENT_NOTE_ON || header.type == CLAP_EVENT_NOTE_OFF ||
            header.type == CLAP_EVENT_NOTE_CHOKE) {
            const auto& note = *reinterpret_cast<const clap_event_note_t*>(&header);
            ++diag_.clap_note_events;
            if (header.type == CLAP_EVENT_NOTE_ON) {
                if (note.key >= 0 && note.key < 128) held_[static_cast<std::size_t>(note.key)] = 1;
                diag_.last_note_pitch = note.key;
                diag_.last_note_velocity = static_cast<std::int32_t>(std::lround(note.velocity * 127.0));
                diag_.last_note_frame = static_cast<std::uint64_t>(frame + static_cast<std::int64_t>(header.time));
                ++diag_.note_ons;
            } else if (header.type == CLAP_EVENT_NOTE_OFF) {
                if (note.key >= 0 && note.key < 128) held_[static_cast<std::size_t>(note.key)] = 0;
                diag_.last_note_off_frame = static_cast<std::uint64_t>(frame + static_cast<std::int64_t>(header.time));
                ++diag_.note_offs;
            } else {
                held_.fill(0);
            }
            return;
        }
        if (header.type == CLAP_EVENT_MIDI) {
            const auto& midi = *reinterpret_cast<const clap_event_midi_t*>(&header);
            ++diag_.midi_events;
            const auto status = midi.data[0] & 0xf0;
            const auto d1 = midi.data[1] & 0x7f;
            const auto d2 = midi.data[2] & 0x7f;
            const auto at = static_cast<std::uint64_t>(frame + static_cast<std::int64_t>(header.time));
            if (status == 0x90 && d2) {
                held_[d1] = 1;
                diag_.last_note_pitch = d1;
                diag_.last_note_velocity = d2;
                diag_.last_note_frame = at;
                ++diag_.note_ons;
            } else if (status == 0x80 || (status == 0x90 && !d2)) {
                held_[d1] = 0;
                diag_.last_note_off_frame = at;
                ++diag_.note_offs;
            } else if (status == 0xb0) {
                diag_.last_cc_number = d1;
                diag_.last_cc = d2;
                diag_.last_cc_frame = at;
                diag_.has_cc = 1;
            } else if (status == 0xe0) {
                diag_.last_pitch_bend = d1 | (d2 << 7);
                diag_.last_pitch_bend_frame = at;
                diag_.has_pitch_bend = 1;
            } else if (status == 0xd0) {
                diag_.last_pressure = d1;
                diag_.last_pressure_frame = at;
                diag_.has_pressure = 1;
            }
            return;
        }
        if (header.type == CLAP_EVENT_PARAM_VALUE) {
            const auto& param = *reinterpret_cast<const clap_event_param_value_t*>(&header);
            ++diag_.param_events;
            const auto index = find_param(param.param_id);
            if (index >= 0) {
                const auto& spec = specs_[static_cast<std::size_t>(index)];
                values_[static_cast<std::size_t>(index)] = std::clamp(param.value, spec.minimum, spec.maximum);
            }
            diag_.last_param_id = static_cast<std::int32_t>(param.param_id);
            diag_.last_param_value = param.value;
            diag_.last_param_frame = static_cast<std::uint64_t>(frame + static_cast<std::int64_t>(header.time));
            return;
        }
        if (header.type == CLAP_EVENT_TRANSPORT) {
            const auto& t = *reinterpret_cast<const clap_event_transport_t*>(&header);
            diag_.transport_present = 1;
            diag_.transport_flags = t.flags;
            diag_.transport_tempo = t.tempo;
            diag_.transport_beats = t.song_pos_beats;
            diag_.transport_seconds = t.song_pos_seconds;
            diag_.transport_tsig_num = t.tsig_num;
            diag_.transport_tsig_den = t.tsig_denom;
            diag_.transport_looping = (t.flags & CLAP_TRANSPORT_IS_LOOP_ACTIVE) ? 1 : 0;
            diag_.transport_playing = (t.flags & CLAP_TRANSPORT_IS_PLAYING) ? 1 : 0;
            return;
        }
    }
    static std::int32_t CLAP_ABI process_cb(const clap_plugin_t* plugin, const clap_process_t* process) {
        auto& p = self(plugin);
        p.require_audio();
        if (!process || !p.active_ || !p.processing_ || !process->frames_count || process->frames_count > 4096)
            return CLAP_PROCESS_ERROR;
        if (!process->audio_outputs || process->audio_outputs_count != 1) return CLAP_PROCESS_ERROR;
        const auto inputs = p.module_.instrument ? 0u : 1u;
        if (process->audio_inputs_count != inputs) return CLAP_PROCESS_ERROR;
        auto& out = process->audio_outputs[0];
        if (!out.data32 || out.channel_count != 2 || !out.data32[0] || !out.data32[1]) return CLAP_PROCESS_ERROR;
        if (inputs) {
            const auto& in = process->audio_inputs[0];
            if (!in.data32 || in.channel_count != 2 || !in.data32[0] || !in.data32[1]) return CLAP_PROCESS_ERROR;
        }
        if (p.crash_event_ && WaitForSingleObject(p.crash_event_, 0) == WAIT_OBJECT_0) TerminateProcess(GetCurrentProcess(), 71);
        if (p.hang_event_ && WaitForSingleObject(p.hang_event_, 0) == WAIT_OBJECT_0) Sleep(INFINITE);
        if (p.module_.variant("busy")) {
            if (const auto text = GetEnvironmentVariableA("KJ_TEST_CLAP_BUSY_US", nullptr, 0); text > 1) {
                std::string value(text, '\0');
                GetEnvironmentVariableA("KJ_TEST_CLAP_BUSY_US", value.data(), text);
                const auto us = std::atoi(value.c_str());
                LARGE_INTEGER frequency{}, now{};
                QueryPerformanceFrequency(&frequency);
                QueryPerformanceCounter(&now);
                const auto until = now.QuadPart + static_cast<LONGLONG>(us) * frequency.QuadPart / 1'000'000;
                do { QueryPerformanceCounter(&now); YieldProcessor(); } while (now.QuadPart < until);
            }
        }
        ++p.diag_.blocks;
        p.diag_.context_frame = process->steady_time;
        if (const auto* t = process->transport) {
            p.diag_.transport_present = 1;
            p.diag_.transport_flags = t->flags;
            p.diag_.transport_tempo = t->tempo;
            p.diag_.transport_beats = t->song_pos_beats;
            p.diag_.transport_seconds = t->song_pos_seconds;
            p.diag_.transport_tsig_num = t->tsig_num;
            p.diag_.transport_tsig_den = t->tsig_denom;
            p.diag_.transport_bar_number = t->bar_number;
            p.diag_.transport_bar_start = t->bar_start;
            p.diag_.transport_looping = (t->flags & CLAP_TRANSPORT_IS_LOOP_ACTIVE) ? 1 : 0;
            p.diag_.transport_playing = (t->flags & CLAP_TRANSPORT_IS_PLAYING) ? 1 : 0;
        } else {
            p.diag_.transport_present = 0;
        }
        const auto* in_events = process->in_events;
        const auto event_count = in_events && in_events->size && in_events->get ? in_events->size(in_events) : 0u;
        std::uint32_t event_index = 0;
        const auto apply_until = [&](std::uint32_t frame_index) {
            while (event_index < event_count) {
                const auto* header = in_events->get(in_events, event_index);
                if (!header) {
                    ++event_index;
                    continue;
                }
                if (header->time > frame_index) break;
                p.apply_event(*header, process->steady_time);
                ++event_index;
            }
        };
        const auto frames = process->frames_count;
        for (std::uint32_t i = 0; i < frames; ++i) {
            apply_until(i);
            if (p.module_.instrument) {
                bool sounding = false;
                for (const auto value : p.held_) if (value) { sounding = true; break; }
                double level = p.value_of(10, 0.25);
                const double trim = static_cast<double>(p.trim_);
                const bool soft = p.value_of(11, 0.0) >= 0.5;
                const double out_value = sounding ? level * trim * (soft ? 0.5 : 1.0) : 0.0;
                out.data32[0][i] = static_cast<float>(out_value);
                out.data32[1][i] = static_cast<float>(-0.5 * out_value);
            } else {
                const auto gain = static_cast<float>(p.value_of(20, 0.5));
                const float l = process->audio_inputs[0].data32[0][i];
                const float r = process->audio_inputs[0].data32[1][i];
                if (p.delay_length_) {
                    const auto read = (p.delay_pos_ + 2048u - p.delay_length_) % 2048u;
                    out.data32[0][i] = p.delay_left_[read] * gain;
                    out.data32[1][i] = p.delay_right_[read] * gain;
                    p.delay_left_[p.delay_pos_] = l;
                    p.delay_right_[p.delay_pos_] = r;
                    p.delay_pos_ = (p.delay_pos_ + 1) % 2048u;
                } else {
                    out.data32[0][i] = l * gain;
                    out.data32[1][i] = r * gain;
                }
            }
        }
        if (p.module_.changing_latency()) {
            ++p.latency_blocks_;
            if (p.latency_blocks_ == 1) {
                p.latency_current_.store(32u, std::memory_order_release);
                if (p.host_latency_ && p.host_latency_->changed) p.host_latency_->changed(p.host_);
            }
        } else if (p.module_.endless_latency()) {
            ++p.latency_blocks_;
            p.latency_current_.store((p.latency_blocks_ % 64u) + 1u, std::memory_order_release);
            if (p.host_latency_ && p.host_latency_->changed) p.host_latency_->changed(p.host_);
        }
        return CLAP_PROCESS_CONTINUE;
    }
    static const void* CLAP_ABI get_extension_cb(const clap_plugin_t* plugin, const char* id) {
        if (!id) return nullptr;
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &params_extension();
        if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &state_extension();
        if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &audio_ports_extension();
        if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &note_ports_extension();
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) return &latency_extension();
        if (std::strcmp(id, CLAP_EXT_TAIL) == 0) return &tail_extension();
        if (std::strcmp(id, CLAP_EXT_RENDER) == 0) return &render_extension();
        if (std::strcmp(id, CLAP_EXT_GUI) == 0 && !self(plugin).module_.no_window()) return &gui_extension();
        return nullptr;
    }
    static void CLAP_ABI on_main_thread_cb(const clap_plugin_t*) {}

    // params
    static const clap_plugin_params_t& params_extension() {
        static const clap_plugin_params_t ext{
            &FixturePlugin::params_count, &FixturePlugin::params_get_info, &FixturePlugin::params_get_value,
            &FixturePlugin::params_value_to_text, &FixturePlugin::params_text_to_value, &FixturePlugin::params_flush};
        return ext;
    }
    static std::uint32_t CLAP_ABI params_count(const clap_plugin_t* plugin) {
        const auto& p = self(plugin);
        p.require_main();
        return static_cast<std::uint32_t>(p.specs_.size());
    }
    static bool CLAP_ABI params_get_info(const clap_plugin_t* plugin, std::uint32_t index, clap_param_info_t* info) {
        const auto& p = self(plugin);
        p.require_main();
        if (!info || index >= p.specs_.size()) return false;
        const auto& spec = p.specs_[index];
        *info = {};
        info->id = spec.id;
        info->flags = spec.flags;
        info->cookie = const_cast<double*>(&p.values_[index]);
        std::snprintf(info->name, sizeof(info->name), "%s", spec.name.c_str());
        std::snprintf(info->module, sizeof(info->module), "%s", spec.module.c_str());
        info->min_value = spec.minimum;
        info->max_value = spec.maximum;
        info->default_value = spec.initial;
        return true;
    }
    static bool CLAP_ABI params_get_value(const clap_plugin_t* plugin, clap_id id, double* out) {
        const auto& p = self(plugin);
        p.require_main();
        if (!out) return false;
        const auto index = p.find_param(id);
        if (index < 0) return false;
        *out = p.values_[static_cast<std::size_t>(index)];
        return true;
    }
    static std::string format_text(const ParamSpec& spec, double value) {
        char buffer[128]{};
        switch (spec.text_kind) {
        case 1: std::snprintf(buffer, sizeof(buffer), "%.1f %%", value * 100.0); break;
        case 2: std::snprintf(buffer, sizeof(buffer), "%s", value >= 0.5 ? "On" : "Off"); break;
        case 3: std::snprintf(buffer, sizeof(buffer), "%.0f Hz", value); break;
        case 4: {
            const auto index = static_cast<int>(std::lround(value));
            if (spec.enum_labels && index >= 0 && index < spec.enum_count)
                std::snprintf(buffer, sizeof(buffer), "%s", spec.enum_labels[index]);
            else std::snprintf(buffer, sizeof(buffer), "%d", index);
            break;
        }
        case 5: std::snprintf(buffer, sizeof(buffer), "%.2f", value); break;
        default: std::snprintf(buffer, sizeof(buffer), "%.4f", value); break;
        }
        return buffer;
    }
    static bool CLAP_ABI params_value_to_text(const clap_plugin_t* plugin, clap_id id, double value,
                                              char* out, std::uint32_t capacity) {
        const auto& p = self(plugin);
        p.require_main();
        if (!out || !capacity) return false;
        const auto index = p.find_param(id);
        if (index < 0) return false;
        const auto text = format_text(p.specs_[static_cast<std::size_t>(index)], value);
        if (text.size() >= capacity) return false;
        std::memcpy(out, text.c_str(), text.size() + 1);
        return true;
    }
    static bool CLAP_ABI params_text_to_value(const clap_plugin_t* plugin, clap_id id, const char* text, double* out) {
        const auto& p = self(plugin);
        p.require_main();
        if (!text || !out) return false;
        const auto index = p.find_param(id);
        if (index < 0) return false;
        const auto& spec = p.specs_[static_cast<std::size_t>(index)];
        if (spec.text_kind == 2) {
            if (_stricmp(text, "On") == 0) { *out = 1.0; return true; }
            if (_stricmp(text, "Off") == 0) { *out = 0.0; return true; }
            return false;
        }
        if (spec.text_kind == 4 && spec.enum_labels) {
            for (int i = 0; i < spec.enum_count; ++i)
                if (_stricmp(text, spec.enum_labels[i]) == 0) {
                    *out = static_cast<double>(i);
                    return true;
                }
            return false;
        }
        char* end{};
        const auto number = std::strtod(text, &end);
        if (end == text || !std::isfinite(number)) return false;
        while (*end == ' ' || *end == '\t') ++end;
        double value = number;
        if (spec.text_kind == 1 && (*end == '%' || (end != text && *end == 0 && number > 1.0))) value = number / 100.0;
        else if (spec.text_kind == 1 && *end == 0 && number <= 1.0) value = number;
        *out = std::clamp(value, spec.minimum, spec.maximum);
        return true;
    }
    static void CLAP_ABI params_flush(const clap_plugin_t* plugin, const clap_input_events_t* in,
                                      const clap_output_events_t*) {
        auto& p = self(plugin);
        if (p.active_) p.require_audio();
        else p.require_main();
        if (!in || !in->size || !in->get) return;
        const auto count = in->size(in);
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto* header = in->get(in, i);
            if (!header) continue;
            if (header->type == CLAP_EVENT_PARAM_VALUE) {
                const auto& value = *reinterpret_cast<const clap_event_param_value_t*>(header);
                const auto index = p.find_param(value.param_id);
                if (index >= 0) {
                    const auto& spec = p.specs_[static_cast<std::size_t>(index)];
                    p.values_[static_cast<std::size_t>(index)] = std::clamp(value.value, spec.minimum, spec.maximum);
                }
                ++p.diag_.param_events;
                p.diag_.last_param_id = static_cast<std::int32_t>(value.param_id);
                p.diag_.last_param_value = value.value;
                p.diag_.last_param_frame = p.diag_.context_frame + header->time;
            }
        }
    }

    // state
    static const clap_plugin_state_t& state_extension() {
        static const clap_plugin_state_t ext{&FixturePlugin::state_save, &FixturePlugin::state_load};
        return ext;
    }
    static bool CLAP_ABI state_save(const clap_plugin_t* plugin, const clap_ostream_t* stream) {
        auto& p = self(plugin);
        p.require_main();
        editor_fault(L"capture");
        if (!stream || !stream->write) return false;
        std::vector<std::uint8_t> payload;
        payload.resize(16 + p.values_.size() * 8 + 4 + sizeof(Diagnostics));
        std::memcpy(payload.data(), state_magic, 8);
        const auto version = state_version;
        const auto count = static_cast<std::uint32_t>(p.specs_.size());
        std::memcpy(payload.data() + 8, &version, 4);
        std::memcpy(payload.data() + 12, &count, 4);
        std::size_t at = 16;
        for (const auto value : p.values_) { std::memcpy(payload.data() + at, &value, 8); at += 8; }
        const float trim = p.trim_;
        std::memcpy(payload.data() + at, &trim, 4); at += 4;
        if (is_editor_child()) {
            const Diagnostics stable{};
            std::memcpy(payload.data() + at, &stable, sizeof(Diagnostics));
        } else {
            std::memcpy(payload.data() + at, &p.diag_, sizeof(Diagnostics));
        }
        if (p.module_.wrong_size()) payload.resize(payload.size() > 4 ? payload.size() - 4 : 0);
        if (!write_all(stream, payload.data(), payload.size())) return false;
        if (p.module_.huge_state()) {
            std::vector<std::uint8_t> padding(300 * 1024, 0);
            if (!write_all(stream, padding.data(), padding.size())) return false;
        }
        return true;
    }
    static bool CLAP_ABI state_load(const clap_plugin_t* plugin, const clap_istream_t* stream) {
        auto& p = self(plugin);
        p.require_main();
        if (!stream || !stream->read) return false;
        if (p.module_.refused_state()) return false;
        std::array<std::uint8_t, 8> magic{};
        if (!read_all(stream, magic.data(), magic.size()) || std::memcmp(magic.data(), state_magic, 8) != 0) return false;
        std::uint32_t version{}, count{};
        if (!read_all(stream, &version, 4) || version != state_version) return false;
        if (!read_all(stream, &count, 4) || count != p.specs_.size()) return false;
        std::vector<double> values(count);
        if (!read_all(stream, values.data(), values.size() * 8)) return false;
        float trim{};
        if (!read_all(stream, &trim, 4) || !std::isfinite(trim)) return false;
        Diagnostics diagnostics{};
        if (!read_all(stream, &diagnostics, sizeof(Diagnostics))) return false;
        if (p.module_.wrong_size()) return false;
        std::uint8_t extra{};
        if (stream->read(stream, &extra, 1) > 0) return false;
        for (std::size_t i = 0; i < values.size(); ++i)
            p.values_[i] = std::clamp(values[i], p.specs_[i].minimum, p.specs_[i].maximum);
        p.trim_ = trim;
        p.diag_ = diagnostics;
        return true;
    }

    // audio ports
    static const clap_plugin_audio_ports_t& audio_ports_extension() {
        static const clap_plugin_audio_ports_t ext{&FixturePlugin::ports_count, &FixturePlugin::ports_get};
        return ext;
    }
    static std::uint32_t CLAP_ABI ports_count(const clap_plugin_t* plugin, bool is_input) {
        const auto& p = self(plugin);
        p.require_main();
        if (p.module_.instrument) return is_input ? 0u : 1u;
        return 1u;
    }
    static bool CLAP_ABI ports_get(const clap_plugin_t* plugin, std::uint32_t index, bool is_input,
                                   clap_audio_port_info_t* info) {
        const auto& p = self(plugin);
        p.require_main();
        if (!info || index != 0 || (p.module_.instrument && is_input)) return false;
        *info = {};
        info->id = is_input ? 1u : 2u;
        std::snprintf(info->name, sizeof(info->name), "%s", is_input ? "Input" : "Output");
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = p.module_.mono() ? 1u : 2u;
        info->port_type = p.module_.mono() ? CLAP_PORT_MONO : CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }

    // note ports
    static const clap_plugin_note_ports_t& note_ports_extension() {
        static const clap_plugin_note_ports_t ext{&FixturePlugin::note_ports_count, &FixturePlugin::note_ports_get};
        return ext;
    }
    static std::uint32_t CLAP_ABI note_ports_count(const clap_plugin_t* plugin, bool is_input) {
        const auto& p = self(plugin);
        p.require_main();
        return p.module_.instrument && is_input ? 1u : 0u;
    }
    static bool CLAP_ABI note_ports_get(const clap_plugin_t* plugin, std::uint32_t index, bool is_input,
                                        clap_note_port_info_t* info) {
        const auto& p = self(plugin);
        p.require_main();
        if (!info || index != 0 || !p.module_.instrument || !is_input) return false;
        *info = {};
        info->id = 0;
        info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
        info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
        std::snprintf(info->name, sizeof(info->name), "Notes");
        return true;
    }

    // latency and tail
    static const clap_plugin_latency_t& latency_extension() {
        static const clap_plugin_latency_t ext{&FixturePlugin::latency_get};
        return ext;
    }
    static std::uint32_t CLAP_ABI latency_get(const clap_plugin_t* plugin) {
        return self(plugin).latency_current_.load(std::memory_order_acquire);
    }
    static const clap_plugin_tail_t& tail_extension() {
        static const clap_plugin_tail_t ext{&FixturePlugin::tail_get};
        return ext;
    }
    static std::uint32_t CLAP_ABI tail_get(const clap_plugin_t* plugin) {
        const auto& p = self(plugin);
        if (p.module_.over_tail()) return 48'000u * 121u;
        if (p.module_.infinite_tail()) return 0x7fffffffu;
        if (p.module_.tail_delay()) return 4800;
        return 0;
    }
    static const clap_plugin_render_t& render_extension() {
        static const clap_plugin_render_t ext{&FixturePlugin::render_hard_realtime, &FixturePlugin::render_set};
        return ext;
    }
    static bool CLAP_ABI render_hard_realtime(const clap_plugin_t* plugin) {
        return self(plugin).module_.hard_realtime();
    }
    static bool CLAP_ABI render_set(const clap_plugin_t*, clap_plugin_render_mode) { return true; }
    // GUI: a real Win32 child/float window where clicks edit state like a vendor editor.
    static LRESULT CALLBACK gui_wnd_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* p = reinterpret_cast<FixturePlugin*>(static_cast<std::uintptr_t>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)));
        if (message == WM_NCCREATE) {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            p = static_cast<FixturePlugin*>(create->lpCreateParams);
            if (p) {
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(p));
                p->gui_hwnd_ = hwnd;
            }
        }
        if (!p) return DefWindowProcW(hwnd, message, wparam, lparam);
        switch (message) {
        case WM_LBUTTONDOWN:
            editor_fault(L"gesture");
            p->click_edit(false);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_RBUTTONDOWN:
            editor_fault(L"gesture");
            p->click_edit(true);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_LBUTTONDBLCLK: {
            if (!p->host_ || !p->host_->get_extension) return 0;
            const auto* host_gui = static_cast<const clap_host_gui_t*>(
                p->host_->get_extension(p->host_, CLAP_EXT_GUI));
            if (!host_gui || !host_gui->request_resize) return 0;
            const auto width = p->gui_width_ + 40;
            const auto height = p->gui_height_ + 20;
            if (host_gui->request_resize(p->host_, width, height)) {
                p->gui_width_ = width;
                p->gui_height_ = height;
                if (p->gui_hwnd_)
                    SetWindowPos(p->gui_hwnd_, nullptr, 0, 0, static_cast<int>(width), static_cast<int>(height),
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                ++p->diag_.gui_resizes;
                p->diag_.gui_width = width;
                p->diag_.gui_height = height;
            }
            return 0;
        }
        case WM_CLOSE:
            if (p->gui_floating_) {
                p->close_floating();
                return 0;
            }
            break;
        case WM_NCDESTROY:
            if (p->gui_hwnd_ == hwnd) p->gui_hwnd_ = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        default: break;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    static void ensure_gui_class() {
        static const ATOM atom = [] {
            WNDCLASSW wc{};
            wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
            wc.lpfnWndProc = &FixturePlugin::gui_wnd_proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
            wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(LTGRAY_BRUSH));
            wc.lpszClassName = L"KJClapFixtureWindow";
            return RegisterClassW(&wc);
        }();
        (void)atom;
    }
    void click_edit(bool secondary) {
        ++diag_.gui_click_edits;
        if (secondary) {
            trim_ = trim_ == 1.0f ? 1.25f : 1.0f;
            return;
        }
        const auto id = module_.instrument ? 10u : 20u;
        const auto index = find_param(id);
        if (index >= 0) {
            auto& value = values_[static_cast<std::size_t>(index)];
            value = value == 0.75 ? 0.25 : 0.75;
        }
    }
    void close_floating() {
        if (const auto hwnd = gui_hwnd_) {
            gui_hwnd_ = nullptr;
            DestroyWindow(hwnd);
        }
        ++diag_.close_requests;
        if (host_ && host_->get_extension) {
            const auto* host_gui = static_cast<const clap_host_gui_t*>(
                host_->get_extension(host_, CLAP_EXT_GUI));
            if (host_gui && host_gui->closed) host_gui->closed(host_, true);
        }
    }
    static bool CLAP_ABI gui_is_api_supported(const clap_plugin_t* plugin, const char* api, bool is_floating) {
        const auto& p = self(plugin);
        p.require_main();
        if (!api || std::strcmp(api, CLAP_WINDOW_API_WIN32) != 0) return false;
        if (p.module_.floating_only()) return is_floating;
        return true;
    }
    static bool CLAP_ABI gui_get_preferred_api(const clap_plugin_t* plugin, const char** api, bool* is_floating) {
        const auto& p = self(plugin);
        p.require_main();
        if (!api || !is_floating) return false;
        *api = CLAP_WINDOW_API_WIN32;
        *is_floating = p.module_.floating_only();
        return true;
    }
    static bool CLAP_ABI gui_create(const clap_plugin_t* plugin, const char* api, bool is_floating) {
        auto& p = self(plugin);
        p.require_main();
        if (p.gui_created_ || !api || std::strcmp(api, CLAP_WINDOW_API_WIN32) != 0) return false;
        if (p.module_.floating_only() && !is_floating) return false;
        editor_fault(L"create");
        ensure_gui_class();
        p.gui_created_ = true;
        p.gui_floating_ = is_floating;
        ++p.diag_.gui_creates;
        p.diag_.gui_floating = is_floating ? 1u : 0u;
        p.diag_.gui_width = p.gui_width_;
        p.diag_.gui_height = p.gui_height_;
        if (is_floating) {
            const auto ex = WS_EX_TOOLWINDOW;
            const auto style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME;
            const auto hwnd = CreateWindowExW(ex, L"KJClapFixtureWindow", L"KJ CLAP Fixture", style,
                                              0, 0, static_cast<int>(p.gui_width_), static_cast<int>(p.gui_height_),
                                              nullptr, nullptr, GetModuleHandleW(nullptr), &p);
            if (!hwnd) {
                p.gui_created_ = false;
                return false;
            }
            p.gui_hwnd_ = hwnd;
        }
        return true;
    }
    static void CLAP_ABI gui_destroy(const clap_plugin_t* plugin) {
        auto& p = self(plugin);
        p.require_main();
        if (!p.gui_created_) return;
        if (p.gui_hwnd_) {
            const auto hwnd = p.gui_hwnd_;
            p.gui_hwnd_ = nullptr;
            DestroyWindow(hwnd);
        }
        p.gui_created_ = false;
        p.gui_floating_ = false;
        p.gui_parent_ = nullptr;
        p.gui_transient_ = nullptr;
        ++p.diag_.gui_destroys;
    }
    static bool CLAP_ABI gui_set_scale(const clap_plugin_t* plugin, double scale) {
        auto& p = self(plugin);
        p.require_main();
        if (!p.gui_created_ || !std::isfinite(scale) || scale <= 0) return false;
        p.gui_scale_ = scale;
        ++p.diag_.gui_scales;
        return true;
    }
    static bool CLAP_ABI gui_get_size(const clap_plugin_t* plugin, std::uint32_t* width, std::uint32_t* height) {
        const auto& p = self(plugin);
        p.require_main();
        if (!p.gui_created_ || !width || !height) return false;
        *width = p.gui_width_;
        *height = p.gui_height_;
        return true;
    }
    static bool CLAP_ABI gui_can_resize(const clap_plugin_t* plugin) {
        const auto& p = self(plugin);
        p.require_main();
        return p.gui_created_ && !p.gui_floating_;
    }
    static bool CLAP_ABI gui_get_resize_hints(const clap_plugin_t* plugin, clap_gui_resize_hints_t* hints) {
        const auto& p = self(plugin);
        p.require_main();
        if (!hints) return false;
        hints->can_resize_horizontally = true;
        hints->can_resize_vertically = true;
        hints->preserve_aspect_ratio = false;
        hints->aspect_ratio_width = 0;
        hints->aspect_ratio_height = 0;
        return p.gui_created_;
    }
    static bool CLAP_ABI gui_adjust_size(const clap_plugin_t* plugin, std::uint32_t* width, std::uint32_t* height) {
        const auto& p = self(plugin);
        p.require_main();
        if (!p.gui_created_ || !width || !height || !*width || !*height) return false;
        *width = std::clamp(*width, 240u, 2048u);
        *height = std::clamp(*height, 120u, 1536u);
        return true;
    }
    static bool CLAP_ABI gui_set_size(const clap_plugin_t* plugin, std::uint32_t width, std::uint32_t height) {
        auto& p = self(plugin);
        p.require_main();
        if (!p.gui_created_ || !width || !height || width > 4096 || height > 4096) return false;
        p.gui_width_ = width;
        p.gui_height_ = height;
        p.diag_.gui_width = width;
        p.diag_.gui_height = height;
        if (p.gui_hwnd_)
            SetWindowPos(p.gui_hwnd_, nullptr, 0, 0, static_cast<int>(width), static_cast<int>(height),
                         SWP_NOZORDER | SWP_NOACTIVATE);
        return true;
    }
    static bool CLAP_ABI gui_set_parent(const clap_plugin_t* plugin, const clap_window_t* window) {
        auto& p = self(plugin);
        p.require_main();
        if (!p.gui_created_ || p.gui_floating_ || !window || !window->api ||
            std::strcmp(window->api, CLAP_WINDOW_API_WIN32) != 0 || !window->win32) return false;
        const auto parent = static_cast<HWND>(window->win32);
        if (p.gui_hwnd_) {
            SetParent(p.gui_hwnd_, parent);
        } else {
            p.gui_hwnd_ = CreateWindowExW(0, L"KJClapFixtureWindow", L"KJ CLAP Fixture", WS_CHILD,
                                          0, 0, static_cast<int>(p.gui_width_), static_cast<int>(p.gui_height_),
                                          parent, nullptr, GetModuleHandleW(nullptr), &p);
            if (!p.gui_hwnd_) return false;
        }
        p.gui_parent_ = parent;
        SetWindowPos(p.gui_hwnd_, nullptr, 0, 0, static_cast<int>(p.gui_width_),
                     static_cast<int>(p.gui_height_), SWP_NOZORDER | SWP_NOACTIVATE);
        ++p.diag_.gui_parents;
        return true;
    }
    static bool CLAP_ABI gui_set_transient(const clap_plugin_t* plugin, const clap_window_t* window) {
        auto& p = self(plugin);
        p.require_main();
        if (!p.gui_created_ || !p.gui_floating_ || !window || !window->api ||
            std::strcmp(window->api, CLAP_WINDOW_API_WIN32) != 0 || !window->win32) return false;
        p.gui_transient_ = static_cast<HWND>(window->win32);
        if (p.gui_hwnd_)
            SetWindowLongPtrW(p.gui_hwnd_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(p.gui_transient_));
        ++p.diag_.gui_transients;
        return true;
    }
    static void CLAP_ABI gui_suggest_title(const clap_plugin_t* plugin, const char* title) {
        auto& p = self(plugin);
        p.require_main();
        if (!p.gui_hwnd_ || !title) return;
        const auto length = std::strlen(title);
        const auto wide = MultiByteToWideChar(CP_UTF8, 0, title, static_cast<int>(length), nullptr, 0);
        if (wide <= 0) return;
        std::wstring text(static_cast<std::size_t>(wide), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, title, static_cast<int>(length), text.data(), wide);
        SetWindowTextW(p.gui_hwnd_, text.c_str());
    }
    static bool CLAP_ABI gui_show(const clap_plugin_t* plugin) {
        auto& p = self(plugin);
        p.require_main();
        if (!p.gui_created_) return false;
        if (p.gui_hwnd_) ShowWindow(p.gui_hwnd_, SW_SHOWNA);
        ++p.diag_.gui_shows;
        if (p.gui_own_pending_) {
            p.gui_own_pending_ = false;
            if (p.trim_ < 2.0f) p.trim_ = std::min(2.0f, p.trim_ + 0.25f);
            ++p.diag_.gui_own_changes;
            if (p.host_state_ && p.host_state_->mark_dirty) p.host_state_->mark_dirty(p.host_);
        }
        return true;
    }
    static bool CLAP_ABI gui_hide(const clap_plugin_t* plugin) {
        auto& p = self(plugin);
        p.require_main();
        if (!p.gui_created_) return false;
        if (p.gui_hwnd_) ShowWindow(p.gui_hwnd_, SW_HIDE);
        ++p.diag_.gui_hides;
        return true;
    }
    static const clap_plugin_gui_t& gui_extension() {
        static const clap_plugin_gui_t ext{
            &FixturePlugin::gui_is_api_supported, &FixturePlugin::gui_get_preferred_api,
            &FixturePlugin::gui_create, &FixturePlugin::gui_destroy, &FixturePlugin::gui_set_scale,
            &FixturePlugin::gui_get_size, &FixturePlugin::gui_can_resize, &FixturePlugin::gui_get_resize_hints,
            &FixturePlugin::gui_adjust_size, &FixturePlugin::gui_set_size, &FixturePlugin::gui_set_parent,
            &FixturePlugin::gui_set_transient, &FixturePlugin::gui_suggest_title, &FixturePlugin::gui_show,
            &FixturePlugin::gui_hide};
        return ext;
    }

    const ModuleInfo& module_;
    const clap_host_t* host_{};
    clap_plugin_t plugin_{};
    const clap_host_thread_check_t* thread_check_{};
    const clap_host_latency_t* host_latency_{};
    const clap_host_tail_t* host_tail_{};
    const clap_host_state_t* host_state_{};
    const clap_host_params_t* host_params_{};
    std::vector<ParamSpec> specs_;
    std::vector<double> values_;
    float trim_{1.0f};
    Diagnostics diag_{};
    std::array<std::uint8_t, 128> held_{};
    std::array<float, 2048> delay_left_{}, delay_right_{};
    std::uint32_t delay_pos_{}, delay_length_{};
    std::atomic<std::uint32_t> latency_current_{};
    std::uint32_t latency_blocks_{};
    double rate_{48000.0};
    bool initialized_{}, active_{}, processing_{};
    HANDLE crash_event_{}, hang_event_{};
    HWND gui_hwnd_{}, gui_parent_{}, gui_transient_{};
    std::uint32_t gui_width_{320}, gui_height_{180};
    double gui_scale_{1.0};
    bool gui_created_{}, gui_floating_{}, gui_own_pending_{true};
};

inline bool entry_init(const clap_plugin_descriptor_t* descriptor, bool instrument, const char*) {
    static ModuleInfo storage;
    storage.descriptor = descriptor;
    storage.instrument = instrument;
    storage.stem = module_stem();
    active_module() = &storage;
    if (storage.crash_start()) TerminateProcess(GetCurrentProcess(), 77);
    if (storage.timeout_start()) Sleep(30000);
    if (storage.slow_start()) Sleep(800);
    if (storage.malformed_start()) {
        WCHAR placeholder[2]{};
        (void)placeholder;
        constexpr char invalid[] = "<!invalid>";
        DWORD written{};
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), invalid, sizeof(invalid) - 1, &written, nullptr);
    }
    return true;
}
inline void entry_deinit() { active_module() = nullptr; }
inline std::uint32_t CLAP_ABI factory_count(const clap_plugin_factory_t*);
inline const clap_plugin_descriptor_t* CLAP_ABI factory_descriptor(const clap_plugin_factory_t*, std::uint32_t);
inline const clap_plugin_t* CLAP_ABI factory_create(const clap_plugin_factory_t*, const clap_host_t*, const char*);
inline const clap_plugin_factory_t& factory() {
    static const clap_plugin_factory_t value{&factory_count, &factory_descriptor, &factory_create};
    return value;
}
inline const void* entry_get_factory(const char* id) {
    if (!id || std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) != 0) return nullptr;
    return &factory();
}
inline std::uint32_t CLAP_ABI factory_count(const clap_plugin_factory_t*) { return 1; }
inline const clap_plugin_descriptor_t* CLAP_ABI factory_descriptor(const clap_plugin_factory_t*, std::uint32_t index) {
    const auto* module = active_module();
    return module && index == 0 ? module->descriptor : nullptr;
}
inline const clap_plugin_t* CLAP_ABI factory_create(const clap_plugin_factory_t*, const clap_host_t* host,
                                                    const char* plugin_id) {
    const auto* module = active_module();
    if (!module || !plugin_id || !module->descriptor || std::strcmp(plugin_id, module->descriptor->id) != 0) return nullptr;
    auto* plugin = new FixturePlugin(*module, host);
    return plugin->clap();
}
} // namespace kj::clap_fixture
