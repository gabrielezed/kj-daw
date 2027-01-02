#include "clap_host.hpp"
#include <cstring>

namespace kj::clap {
namespace {
HostContext& context_of(const clap_host_t* host) {
    return *static_cast<HostContext*>(host->host_data);
}
const void* CLAP_ABI host_get_extension(const clap_host_t* host, const char* id) {
    if (!id) return nullptr;
    auto& c = context_of(host);
    if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) return &c.thread_check;
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &c.host_params;
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) return &c.host_latency;
    if (std::strcmp(id, CLAP_EXT_TAIL) == 0) return &c.host_tail;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &c.host_state;
    if (std::strcmp(id, CLAP_EXT_GUI) == 0) return &c.gui;
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &c.audio_ports;
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &c.note_ports;
    if (std::strcmp(id, CLAP_EXT_LOG) == 0) return &c.log;
    return nullptr;
}
void CLAP_ABI host_request_restart(const clap_host_t* host) { context_of(host).request_restart.store(true); }
void CLAP_ABI host_request_process(const clap_host_t* host) { context_of(host).request_process.store(true); }
void CLAP_ABI host_request_callback(const clap_host_t* host) { context_of(host).request_callback.store(true); }
void CLAP_ABI host_params_rescan(const clap_host_t* host, clap_param_rescan_flags flags) {
    context_of(host).param_rescan_flags.fetch_or(flags);
}
void CLAP_ABI host_params_clear(const clap_host_t*, clap_id, clap_param_clear_flags) {}
void CLAP_ABI host_params_request_flush(const clap_host_t* host) { context_of(host).param_flush.store(true); }
void CLAP_ABI host_latency_changed(const clap_host_t* host) { context_of(host).latency_changed.store(true); }
void CLAP_ABI host_tail_changed(const clap_host_t* host) { context_of(host).tail_changed.store(true); }
void CLAP_ABI host_state_mark_dirty(const clap_host_t* host) { context_of(host).state_dirty.store(true); }
void CLAP_ABI host_gui_resize_hints_changed(const clap_host_t* host) { context_of(host).gui_resize_hints.store(true); }
bool CLAP_ABI host_gui_request_resize(const clap_host_t* host, std::uint32_t width, std::uint32_t height) {
    auto& c = context_of(host);
    return c.request_resize ? c.request_resize(width, height) : false;
}
bool CLAP_ABI host_gui_request_show(const clap_host_t* host) {
    auto& c = context_of(host);
    return c.request_show ? c.request_show() : false;
}
bool CLAP_ABI host_gui_request_hide(const clap_host_t* host) {
    auto& c = context_of(host);
    return c.request_hide ? c.request_hide() : false;
}
void CLAP_ABI host_gui_closed(const clap_host_t* host, bool was_destroyed) {
    auto& c = context_of(host);
    c.gui_closed_destroyed.store(was_destroyed);
    c.gui_closed.store(true);
    if (c.on_closed) c.on_closed(was_destroyed);
}
bool CLAP_ABI host_audio_ports_is_rescan_flag_supported(const clap_host_t*, std::uint32_t) { return false; }
void CLAP_ABI host_audio_ports_rescan(const clap_host_t* host, std::uint32_t) { context_of(host).ports_rescan.store(true); }
std::uint32_t CLAP_ABI host_note_ports_supported_dialects(const clap_host_t*) {
    return CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
}
void CLAP_ABI host_note_ports_rescan(const clap_host_t* host, std::uint32_t) { context_of(host).note_ports_rescan.store(true); }
void CLAP_ABI host_log(const clap_host_t* host, clap_log_severity, const char*) {
    context_of(host).log_count.fetch_add(1, std::memory_order_relaxed);
}
bool CLAP_ABI host_is_main_thread(const clap_host_t* host) {
    return GetCurrentThreadId() == context_of(host).main_thread;
}
bool CLAP_ABI host_is_audio_thread(const clap_host_t* host) {
    const auto id = context_of(host).audio_thread.load(std::memory_order_acquire);
    return id != 0 && GetCurrentThreadId() == id;
}
} // namespace

HostContext::HostContext() {
    host.clap_version = CLAP_VERSION;
    host.host_data = this;
    host.name = "KJ";
    host.vendor = "KJ";
    host.url = "https://github.com/gabrielezed/kj-daw";
    host.version = "0.1.0";
    host.get_extension = &host_get_extension;
    host.request_restart = &host_request_restart;
    host.request_process = &host_request_process;
    host.request_callback = &host_request_callback;
    thread_check.is_main_thread = &host_is_main_thread;
    thread_check.is_audio_thread = &host_is_audio_thread;
    host_params.rescan = &host_params_rescan;
    host_params.clear = &host_params_clear;
    host_params.request_flush = &host_params_request_flush;
    host_latency.changed = &host_latency_changed;
    host_tail.changed = &host_tail_changed;
    host_state.mark_dirty = &host_state_mark_dirty;
    gui.resize_hints_changed = &host_gui_resize_hints_changed;
    gui.request_resize = &host_gui_request_resize;
    gui.request_show = &host_gui_request_show;
    gui.request_hide = &host_gui_request_hide;
    gui.closed = &host_gui_closed;
    audio_ports.is_rescan_flag_supported = &host_audio_ports_is_rescan_flag_supported;
    audio_ports.rescan = &host_audio_ports_rescan;
    note_ports.supported_dialects = &host_note_ports_supported_dialects;
    note_ports.rescan = &host_note_ports_rescan;
    log.log = &host_log;
}

void HostContext::service_main() {
    if (request_callback.exchange(false, std::memory_order_acq_rel)) {
        if (const auto* current = plugin.load(std::memory_order_acquire); current && current->on_main_thread)
            current->on_main_thread(current);
    }
}

void HostContext::reset_requests() noexcept {
    request_restart.store(false);
    request_process.store(false);
    request_callback.store(false);
    param_rescan_flags.store(0);
    param_flush.store(false);
    latency_changed.store(false);
    tail_changed.store(false);
    state_dirty.store(false);
    ports_rescan.store(false);
    note_ports_rescan.store(false);
    gui_resize_hints.store(false);
    gui_closed.store(false);
    gui_closed_destroyed.store(false);
}

ClapModule::ClapModule(const std::string& utf8Path) {
    const auto wide = juce::String::fromUTF8(utf8Path.c_str());
    module_ = LoadLibraryExW(wide.toWideCharPointer(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module_) throw Error(ErrorCode::io, "Cannot load the CLAP module");
    const auto proc = GetProcAddress(module_, "clap_entry");
    if (!proc) {
        FreeLibrary(module_);
        module_ = nullptr;
        throw Error(ErrorCode::invalid, "The CLAP module has no clap_entry");
    }
    entry_ = reinterpret_cast<const clap_plugin_entry_t*>(reinterpret_cast<std::uintptr_t>(proc));
    if (!entry_->clap_version.major || !clap_version_is_compatible(entry_->clap_version) ||
        !entry_->init || !entry_->deinit || !entry_->get_factory) {
        FreeLibrary(module_);
        module_ = nullptr;
        throw Error(ErrorCode::invalid, "The CLAP entry point is invalid or incompatible");
    }
    if (!entry_->init(utf8Path.c_str())) {
        FreeLibrary(module_);
        module_ = nullptr;
        throw Error(ErrorCode::invalid, "The CLAP module could not initialize");
    }
    initialized_ = true;
    factory_ = static_cast<const clap_plugin_factory_t*>(entry_->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (!factory_ || !factory_->get_plugin_count || !factory_->get_plugin_descriptor || !factory_->create_plugin) {
        entry_->deinit();
        initialized_ = false;
        FreeLibrary(module_);
        module_ = nullptr;
        throw Error(ErrorCode::invalid, "The CLAP module has no plug-in factory");
    }
}

ClapModule::~ClapModule() {
    if (initialized_ && entry_) entry_->deinit();
    if (module_) FreeLibrary(module_);
}

void ClapPlugin::create(const clap_plugin_factory_t& factory, HostContext& context, const char* id) {
    reset();
    context_ = &context;
    const auto* plugin = factory.create_plugin(&factory, &context.host, id);
    if (!plugin) {
        context_ = nullptr;
        throw Error(ErrorCode::invalid, "The CLAP plug-in class could not be created");
    }
    plugin_ = plugin;
    context.plugin.store(plugin, std::memory_order_release);
    if (!plugin->init || !plugin->destroy || !plugin->activate || !plugin->deactivate ||
        !plugin->start_processing || !plugin->stop_processing || !plugin->reset || !plugin->process) {
        reset();
        throw Error(ErrorCode::invalid, "The CLAP plug-in is missing a required entry point");
    }
    if (!plugin->init(plugin)) {
        reset();
        throw Error(ErrorCode::invalid, "The CLAP plug-in could not initialize");
    }
}

void ClapPlugin::reset() noexcept {
    if (!plugin_) return;
    if (active_ && plugin_->deactivate) plugin_->deactivate(plugin_);
    if (context_) context_->plugin.store(nullptr, std::memory_order_release);
    if (plugin_->destroy) plugin_->destroy(plugin_);
    plugin_ = nullptr;
    context_ = nullptr;
    active_ = false;
}

bool clap_plugin_has_gui(const clap_plugin_t& plugin) {
    if (!plugin.get_extension) return false;
    const auto* gui = static_cast<const clap_plugin_gui_t*>(plugin.get_extension(&plugin, CLAP_EXT_GUI));
    if (!gui || !gui->is_api_supported || !gui->create || !gui->destroy) return false;
    return gui->is_api_supported(&plugin, CLAP_WINDOW_API_WIN32, false) ||
           gui->is_api_supported(&plugin, CLAP_WINDOW_API_WIN32, true);
}

namespace {
bool stereo_port(const clap_plugin_audio_ports_t& ports, const clap_plugin_t& plugin, std::uint32_t index,
                 bool is_input) {
    clap_audio_port_info_t info{};
    if (index != 0 || !ports.get(&plugin, index, is_input, &info)) return false;
    if (!(info.flags & CLAP_AUDIO_PORT_IS_MAIN) || info.channel_count != 2) return false;
    if (info.port_type && info.port_type[0] && std::strcmp(info.port_type, CLAP_PORT_STEREO) != 0) return false;
    return true;
}
bool layout_ok(const ClapPlugin& plugin, bool instrument) {
    const auto& p = plugin.plugin();
    const auto* ports = plugin.audio_ports();
    if (!ports || !ports->count || !ports->get) return false;
    const auto inputs = ports->count(&p, true);
    const auto outputs = ports->count(&p, false);
    if (instrument) {
        if (inputs != 0 || outputs != 1) return false;
        return stereo_port(*ports, p, 0, false);
    }
    if (inputs != 1 || outputs != 1) return false;
    return stereo_port(*ports, p, 0, true) && stereo_port(*ports, p, 0, false);
}
} // namespace

void configure_and_validate_ports(const ClapPlugin& plugin, bool instrument) {
    const auto& p = plugin.plugin();
    const auto* ports = plugin.audio_ports();
    if (!ports || !ports->count || !ports->get)
        throw Error(ErrorCode::invalid, "The CLAP plug-in has no audio ports extension");
    if (!layout_ok(plugin, instrument)) {
        if (const auto* config = plugin.audio_ports_config();
            config && config->count && config->get && config->select) {
            const auto count = std::min(config->count(&p), 64u);
            for (std::uint32_t i = 0; i < count; ++i) {
                clap_audio_ports_config_t item{};
                if (!config->get(&p, i, &item)) continue;
                const bool matches = instrument
                    ? (!item.has_main_input && item.main_input_channel_count == 0 && item.input_port_count == 0 &&
                       item.has_main_output && item.main_output_channel_count == 2 && item.output_port_count == 1)
                    : (item.has_main_input && item.main_input_channel_count == 2 && item.input_port_count == 1 &&
                       item.has_main_output && item.main_output_channel_count == 2 && item.output_port_count == 1);
                if (!matches) continue;
                if (config->select(&p, item.id) && layout_ok(plugin, instrument)) return;
            }
        }
        throw Error(ErrorCode::invalid, instrument
            ? "The CLAP instrument requires a stereo main output without auxiliary audio ports"
            : "The CLAP effect requires a stereo main input and output without auxiliary audio ports");
    }
}

void validate_plugin_surface(const ClapPlugin& plugin, bool instrument) {
    configure_and_validate_ports(plugin, instrument);
    const auto& p = plugin.plugin();
    if (const auto* note_ports = plugin.note_ports(); note_ports && note_ports->count && note_ports->get) {
        if (instrument) {
            if (note_ports->count(&p, false) != 0)
                throw Error(ErrorCode::invalid, "CLAP note outputs are not supported");
            if (note_ports->count(&p, true) != 1)
                throw Error(ErrorCode::invalid, "The CLAP instrument requires one main note input");
            clap_note_port_info_t info{};
            if (!note_ports->get(&p, 0, true, &info) ||
                !(info.supported_dialects & CLAP_NOTE_DIALECT_CLAP) ||
                !(info.supported_dialects & CLAP_NOTE_DIALECT_MIDI))
                throw Error(ErrorCode::invalid, "The CLAP instrument note input does not support CLAP and MIDI events");
        } else if (note_ports->count(&p, true) != 0 || note_ports->count(&p, false) != 0) {
            throw Error(ErrorCode::invalid, "Note input on CLAP effects is not supported");
        }
    } else if (instrument) {
        throw Error(ErrorCode::invalid, "The CLAP instrument has no note input extension");
    }
    const auto* state = plugin.state();
    if (!state || !state->save || !state->load)
        throw Error(ErrorCode::invalid, "The CLAP plug-in has no state extension");
    if (const auto* params = plugin.params(); params) {
        if (!params->count || !params->get_info || !params->get_value || !params->value_to_text || !params->flush)
            throw Error(ErrorCode::invalid, "The CLAP params extension is incomplete");
    }
    if (const auto* render = plugin.render(); render && render->has_hard_realtime_requirement &&
        render->has_hard_realtime_requirement(&p))
        throw Error(ErrorCode::invalid, "The CLAP plug-in requires hard real-time processing, which KJ does not support");
}
} // namespace kj::clap
