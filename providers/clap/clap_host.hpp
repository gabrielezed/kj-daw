#pragma once

#include "clap_api.hpp"
#include <clap/clap.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef small
#undef small
#endif
#ifdef read
#undef read
#endif
#ifdef open
#undef open
#endif
#ifdef write
#undef write
#endif
#ifdef close
#undef close
#endif
#include <atomic>
#include <functional>

namespace kj::clap {

class ClapModule {
public:
    explicit ClapModule(const std::string& utf8Path);
    ~ClapModule();
    ClapModule(const ClapModule&) = delete;
    ClapModule& operator=(const ClapModule&) = delete;
    const clap_plugin_entry_t* entry() const noexcept { return entry_; }
    const clap_plugin_factory_t* factory() const noexcept { return factory_; }

private:
    HMODULE module_{};
    const clap_plugin_entry_t* entry_{};
    const clap_plugin_factory_t* factory_{};
    bool initialized_{};
};

inline constexpr std::uint32_t max_module_classes = 64;

struct HostContext {
    clap_host_t host{};
    clap_host_thread_check_t thread_check{};
    clap_host_params_t host_params{};
    clap_host_latency_t host_latency{};
    clap_host_tail_t host_tail{};
    clap_host_state_t host_state{};
    clap_host_gui_t gui{};
    clap_host_audio_ports_t audio_ports{};
    clap_host_note_ports_t note_ports{};
    clap_host_log_t log{};

    std::uint32_t main_thread{GetCurrentThreadId()};
    std::atomic<std::uint32_t> audio_thread{0};
    std::atomic<bool> request_restart{}, request_process{}, request_callback{};
    std::atomic<std::uint32_t> param_rescan_flags{};
    std::atomic<bool> param_flush{};
    std::atomic<bool> latency_changed{}, tail_changed{}, state_dirty{};
    std::atomic<bool> ports_rescan{}, note_ports_rescan{};
    std::atomic<std::uint32_t> log_count{};
    std::atomic<bool> gui_resize_hints{};
    std::atomic<bool> gui_closed{};
    std::atomic<bool> gui_closed_destroyed{};
    std::function<bool(std::uint32_t, std::uint32_t)> request_resize;
    std::function<bool()> request_show, request_hide;
    std::function<void(bool)> on_closed;
    std::atomic<const clap_plugin_t*> plugin{nullptr};
    std::function<void(const clap_event_header_t&)> output_event;

    HostContext();
    void service_main();
    void reset_requests() noexcept;
};

bool clap_plugin_has_gui(const clap_plugin_t& plugin);

class ClapPlugin {
public:
    ClapPlugin() = default;
    ~ClapPlugin() { reset(); }
    ClapPlugin(const ClapPlugin&) = delete;
    ClapPlugin& operator=(const ClapPlugin&) = delete;

    void create(const clap_plugin_factory_t& factory, HostContext& context, const char* id);
    void reset() noexcept;
    bool valid() const noexcept { return plugin_ != nullptr; }
    const clap_plugin_t& plugin() const noexcept { return *plugin_; }
    HostContext& context() const noexcept { return *context_; }
    bool active() const noexcept { return active_; }
    void mark_active(bool active) noexcept { active_ = active; }

    template<class T>
    const T* extension(const char* id) const {
        if (!plugin_ || !plugin_->get_extension) return nullptr;
        return static_cast<const T*>(plugin_->get_extension(plugin_, id));
    }
    const clap_plugin_params_t* params() const { return extension<clap_plugin_params_t>(CLAP_EXT_PARAMS); }
    const clap_plugin_state_t* state() const { return extension<clap_plugin_state_t>(CLAP_EXT_STATE); }
    const clap_plugin_audio_ports_t* audio_ports() const { return extension<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS); }
    const clap_plugin_audio_ports_config_t* audio_ports_config() const {
        return extension<clap_plugin_audio_ports_config_t>(CLAP_EXT_AUDIO_PORTS_CONFIG);
    }
    const clap_plugin_note_ports_t* note_ports() const { return extension<clap_plugin_note_ports_t>(CLAP_EXT_NOTE_PORTS); }
    const clap_plugin_latency_t* latency() const { return extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY); }
    const clap_plugin_tail_t* tail() const { return extension<clap_plugin_tail_t>(CLAP_EXT_TAIL); }
    const clap_plugin_gui_t* gui() const { return extension<clap_plugin_gui_t>(CLAP_EXT_GUI); }
    const clap_plugin_render_t* render() const { return extension<clap_plugin_render_t>(CLAP_EXT_RENDER); }

private:
    HostContext* context_{};
    const clap_plugin_t* plugin_{};
    bool active_{};
};

// Negotiates the supported stereo main ports, or throws an invalid error naming the reason.
void configure_and_validate_ports(const ClapPlugin& plugin, bool instrument);
void validate_plugin_surface(const ClapPlugin& plugin, bool instrument);
} // namespace kj::clap
