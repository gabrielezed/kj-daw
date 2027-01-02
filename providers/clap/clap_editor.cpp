#include "clap_internal.hpp"
#include "../common/editor_window.hpp"
#include <kj/devices.hpp>
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <utility>

namespace kj::clap {
namespace {
namespace presentation = ::kj::hosting::presentation;
namespace window_detail = ::kj::hosting::presentation::window_detail;
using presentation::Action;
using presentation::Bridge;
using presentation::Capture;
using presentation::Command;
using presentation::Verdict;
using ::kj::hosting::U32;
using ::kj::hosting::U64;
using ::kj::hosting::check;

class ClapEditor final : public juce::Component {
public:
    ClapEditor(std::shared_ptr<ClapOwner> owner, const DeviceState& state, bool instrument, Bridge& bridge,
               HWND host_hwnd, std::function<void(juce::String)> report)
        : owner_(std::move(owner)), instrument_(instrument), bridge_(&bridge), host_hwnd_(host_hwnd),
          report_(std::move(report)) {
        restore_state(*owner_, state);
        auto captured = read_state();
        baseline_ = presentation::Baseline(captured);
        last_state_ = std::move(captured);
        last_values_ = read_values();
        edits_.restart(!bridge_);

        owner_->context.request_resize = [this](std::uint32_t width, std::uint32_t height) {
            if (GetCurrentThreadId() != owner_->context.main_thread) {
                pending_resize_width_.store(width, std::memory_order_relaxed);
                pending_resize_height_.store(height, std::memory_order_relaxed);
                pending_resize_.store(true, std::memory_order_release);
                return true;
            }
            return handle_plugin_resize(width, height);
        };
        owner_->context.request_show = [this] {
            request_show_.store(true, std::memory_order_release);
            return true;
        };
        owner_->context.request_hide = [this] {
            request_hide_.store(true, std::memory_order_release);
            return true;
        };
        owner_->context.on_closed = [this](bool destroyed) {
            closed_destroyed_.store(destroyed, std::memory_order_relaxed);
            closed_pending_.store(true, std::memory_order_release);
        };

        bridge_->touch = [this] { edits_.touch(); };
        bridge_->begin = [this](const Command& command) {
            baseline_.settle(command.decision);
            if (command.decision.verdict == static_cast<unsigned>(Verdict::refuse)) {
                blocked_ = true;
                status_.setText("Change refused. Retry Apply or discard the edit.", juce::dontSendNotification);
            } else if (command.decision.verdict) {
                edits_.saved();
                status_.setText("Track state saved to the current revision.", juce::dontSendNotification);
            }
            if (command.decision.verdict) awaiting_ = false;
        };
        bridge_->pending = [this] {
            return silent_ || (bridge_->capture->reply.proposal.serial
                ? baseline_.newer(changes_)
                : edits_.touched() && baseline_.dirty(changes_));
        };
        bridge_->tick = [this] {
            if (requested_) {
                const bool play = std::exchange(requested_, 0) == 2;
                try {
                    synchronize(true);
                    bridge_->capture->reply.audition = play ? 1u : 0u;
                } catch (const std::exception& e) {
                    report_error(e);
                }
            } else {
                service([this](std::string_view id, ParameterValue value) {
                    if (id.empty()) {
                        bridge_->capture->reply.cancel = 1;
                        return true;
                    }
                    send_parameter(id, value);
                    const auto* real = std::get_if<double>(&value);
                    if (!real) return false;
                    if (!rollback_ || rollback_->id != id || !rollback_verified_) {
                        double previous{};
                        const bool exact = reproduces(DeviceParameter{std::string(id), *real},
                                                      baseline_.committed(), &previous);
                        rollback_verified_ = exact && std::isfinite(previous);
                        rollback_ = rollback_verified_ ? std::optional<DeviceParameter>{
                            DeviceParameter{std::string(id), previous}} : std::nullopt;
                    }
                    auto& reply = bridge_->capture->reply;
                    if (rollback_ && rollback_verified_) {
                        reply.revert_present = 1;
                        reply.revert_kind = static_cast<unsigned>(ParameterKind::continuous);
                        reply.revert = std::get<double>(rollback_->value);
                    } else {
                        reply.revert_present = 0;
                        reply.revert_kind = 0;
                        reply.revert = 0;
                    }
                    return true;
                });
            }
        };

        addAndMakeVisible(panel_);
        addAndMakeVisible(apply_);
        addAndMakeVisible(preview_);
        addAndMakeVisible(status_);
        preview_.setVisible(instrument_);
        apply_.onClick = [this] { checkpoint(false); };
        preview_.onClick = [this] { checkpoint(true); };
        status_.setColour(juce::Label::textColourId, juce::Colours::black);
        status_.setText("Gestures save automatically. Use Apply after edits made inside the plug-in.",
                        juce::dontSendNotification);

        create_gui();
        setSize(std::max(static_cast<int>(plugin_width_), 400), std::max(static_cast<int>(plugin_height_), 100) + 60);
    }

    ~ClapEditor() override {
        if (owner_) {
            owner_->context.request_resize = {};
            owner_->context.request_show = {};
            owner_->context.request_hide = {};
            owner_->context.on_closed = {};
        }
        stop_monitor();
        destroy_gui();
        reference_.reset();
    }

    void front() {
        presented_ = true;
        set_gui_visible(true);
        layout_container();
    }

    void visibility(bool window_visible) {
        if (!gui_created_) return;
        if (window_visible && presented_) set_gui_visible(true);
        else if (!window_visible) set_gui_visible(false);
    }

    void paint(juce::Graphics& graphics) override {
        graphics.fillAll(juce::Colour::fromRGB(32, 34, 38));
    }

    void resized() override {
        auto area = getLocalBounds();
        auto footer = area.removeFromBottom(60).reduced(8, 3);
        auto buttons = footer.removeFromTop(25);
        apply_.setBounds(buttons.removeFromLeft(100));
        preview_.setBounds(buttons.removeFromLeft(125).reduced(3, 0));
        status_.setBounds(footer);
        panel_.setBounds(area);
        if (!laying_out_ && gui_embedded_ && gui_created_ && !resizing_from_plugin_ &&
            area.getWidth() > 0 && area.getHeight() > 0 &&
            (static_cast<std::uint32_t>(area.getWidth()) != plugin_width_ ||
             static_cast<std::uint32_t>(area.getHeight()) != plugin_height_)) {
            const juce::ScopedValueSetter guard(laying_out_, true);
            std::uint32_t width = static_cast<std::uint32_t>(area.getWidth());
            std::uint32_t height = static_cast<std::uint32_t>(area.getHeight());
            if (const auto* gui = owner_->plugin.gui()) {
                if (gui->adjust_size) gui->adjust_size(&owner_->plugin.plugin(), &width, &height);
                if (gui->set_size) gui->set_size(&owner_->plugin.plugin(), width, height);
            }
            plugin_width_ = width;
            plugin_height_ = height;
        }
        layout_container();
    }

    void restore(const DeviceState& state) {
        stop_monitor();
        restore_state(*owner_, state);
        auto current = read_state();
        last_state_ = current;
        last_values_ = read_values();
        if (bridge_) baseline_.restore(bridge_->epoch, changes_, current);
        else {
            baseline_ = presentation::Baseline(current);
            baseline_.unchanged(changes_);
        }
        edits_.restart(!bridge_);
        rollback_.reset();
        rollback_verified_ = false;
        last_sink_ = {};
        last_edit_.reset();
        single_ = -1;
        observed_ = changes_;
        quiet_ = 0;
        silent_ = false;
        blocked_ = false;
        awaiting_ = false;
        requested_ = 0;
    }

    bool dirty() const {
        return silent_ || (edits_.touched() && baseline_.dirty(changes_));
    }

    bool differs() {
        if (dirty()) return true;
        auto current = read_state();
        if (current != last_state_) {
            last_state_ = current;
            single_ = -2;
            ++changes_;
            quiet_ = 0;
        }
        silent_ = edits_.changed(current, baseline_.committed());
        return silent_ || dirty();
    }

    void synchronize(bool apply = false) {
        try {
            auto live = std::exchange(last_edit_, std::nullopt);
            rollback_.reset();
            rollback_verified_ = false;
            const auto serial = changes_;
            auto current = read_state();
            const bool changed = edits_.changed(current, baseline_.committed()) ||
                                 (apply && current != baseline_.committed());
            if (live && changed && !reproduces(*live, current)) live.reset();
            if (serial != changes_) throw Error(ErrorCode::conflict, "Instrument changed during capture. Retry Apply.");
            if (changed) {
                if (bridge_) {
                    auto& proposal = *bridge_->capture;
                    if (live) send_parameter(live->id, live->value);
                    baseline_.propose(proposal.reply.request, serial, current);
                    std::ranges::copy(current.opaque.view(), proposal.preset.begin());
                    proposal.reply.preset_bytes = static_cast<unsigned>(current.opaque.size());
                    proposal.reply.proposal = proposal.reply.request;
                    awaiting_ = true;
                } else {
                    baseline_ = presentation::Baseline(current);
                    baseline_.unchanged(serial);
                }
                last_sink_ = {};
            } else {
                cancel_preview();
                baseline_.unchanged(serial);
            }
            last_state_ = current;
            last_values_ = read_values();
            single_ = -1;
            observed_ = serial;
            quiet_ = 0;
            silent_ = false;
            blocked_ = false;
        } catch (...) {
            cancel_preview();
            throw;
        }
    }

    void service(const ::kj::ParameterSink& send) {
        try {
            owner_->context.service_main();
            process_pending_gui();
            if (!gui_created_) return;
            bool changed = poll_values();
            auto current = read_state();
            if (current != last_state_) {
                last_state_ = current;
                if (!changed) {
                    single_ = -2;
                    ++changes_;
                }
                changed = true;
            }
            if (changed) quiet_ = 0;
            else if (quiet_ < 1000) ++quiet_;
            if (blocked_ || awaiting_) return;
            const auto serial = changes_;
            if (!baseline_.dirty(serial)) return;
            const auto index = single_;
            const auto edit = incremental(index);
            if (serial != observed_) {
                observed_ = serial;
                if (index >= 0 && edit) {
                    last_sink_ = send;
                    last_edit_ = edit;
                    send(edit->id, edit->value);
                } else {
                    cancel_preview();
                    last_edit_.reset();
                }
            }
            if (quiet_ >= 5) synchronize();
        } catch (const std::exception& e) {
            cancel_preview();
            report_error(e);
        }
    }

    void monitor(std::span<const float> left, std::span<const float> right, unsigned rate) {
        if (instrument_ || !gui_created_ || left.empty() || left.size() != right.size() ||
            rate < 8000 || rate > 384000) return;
        try {
            if (!monitor_processor_ || monitor_rate_ != rate) {
                stop_monitor();
                monitor_processor_ = create_monitor_processor(owner_, {rate, 256, 2, false});
                monitor_processor_->activate();
                monitor_active_ = true;
                monitor_rate_ = rate;
            }
            std::array<float, 256> l{}, r{};
            for (std::size_t offset = 0; offset < left.size(); offset += 256) {
                const auto count = std::min<std::size_t>(256, left.size() - offset);
                std::copy_n(left.data() + offset, count, l.begin());
                std::copy_n(right.data() + offset, count, r.begin());
                ProcessorContext context{monitor_frame_, {0}, 120'000, 4, 4, false};
                monitor_processor_->process(context, std::span<const ProcessorEvent>(),
                                            std::span<float>(l.data(), count), std::span<float>(r.data(), count));
                monitor_frame_ += count;
            }
        } catch (...) {
            stop_monitor();
        }
    }

    void set_close_window(std::function<void()> close) { close_window_ = std::move(close); }

private:
    void report_error(const std::exception& error) {
        cancel_preview();
        blocked_ = true;
        status_.setText(juce::String::fromUTF8(error.what()), juce::dontSendNotification);
        if (report_) report_(juce::String::fromUTF8(error.what()));
    }
    void cancel_preview() {
        if (auto sink = std::exchange(last_sink_, {})) sink({}, 0.0);
    }
    void checkpoint(bool play) {
        requested_ = play ? 2 : 1;
    }
    void send_parameter(std::string_view id, ParameterValue value) {
        auto& reply = bridge_->capture->reply;
        presentation::require_frame(id.size() <= reply.parameter.size());
        std::ranges::copy(id, reply.parameter.begin());
        reply.parameter_bytes = static_cast<unsigned>(id.size());
        reply.value_kind = static_cast<unsigned>(ParameterKind::continuous);
        reply.value = std::get<double>(value);
    }
    DeviceState read_state() {
        auto state = capture_state(*owner_);
        validate_state(*owner_, state);
        return state;
    }
    std::vector<double> read_values() {
        const auto& plugin = owner_->plugin.plugin();
        const auto* ext = owner_->plugin.params();
        if (!ext || !ext->get_value)
            throw Error(ErrorCode::format, "The CLAP plug-in has no parameters extension");
        std::vector<double> values;
        values.reserve(owner_->params.size());
        for (const auto& param : owner_->params) {
            double value{};
            if (!ext->get_value(&plugin, param.clap_id, &value) || !std::isfinite(value))
                throw Error(ErrorCode::format, "Invalid CLAP parameter value");
            values.push_back(value);
        }
        return values;
    }
    bool poll_values() {
        auto current = read_values();
        if (current.size() != last_values_.size())
            throw Error(ErrorCode::format, "CLAP parameter layout changed");
        int changed = -1;
        int count = 0;
        for (std::size_t i = 0; i < current.size(); ++i) {
            if (current[i] == last_values_[i]) continue;
            last_values_[i] = current[i];
            changed = static_cast<int>(i);
            ++count;
        }
        if (!count) return false;
        ++changes_;
        quiet_ = 0;
        if (count == 1 && owner_->params[static_cast<std::size_t>(changed)].kind == ParameterKind::continuous) {
            single_ = changed;
            single_value_ = native_value(owner_->params[static_cast<std::size_t>(changed)],
                                         current[static_cast<std::size_t>(changed)]);
        } else {
            single_ = -2;
        }
        return true;
    }
    std::optional<DeviceParameter> incremental(int index) const {
        if (!instrument_) return std::nullopt;
        if (index < 0 || static_cast<std::size_t>(index) >= owner_->params.size()) return std::nullopt;
        const auto& param = owner_->params[static_cast<std::size_t>(index)];
        if (param.kind != ParameterKind::continuous) return std::nullopt;
        const auto* value = std::get_if<double>(&single_value_);
        if (!value || !std::isfinite(*value) || *value < param.minimum || *value > param.maximum)
            return std::nullopt;
        return DeviceParameter{param.id, *value};
    }
    void ensure_reference() {
        if (reference_) return;
        auto reference = std::make_unique<ClapOwner>();
        reference->type = owner_->type;
        reference->name = owner_->name;
        reference->path = owner_->path;
        reference->digest = owner_->digest;
        reference->plugin_id = owner_->plugin_id;
        reference->instrument = owner_->instrument;
        reference->module = owner_->module;
        reference->context.main_thread = owner_->context.main_thread;
        reference->plugin.create(*reference->module->factory(), reference->context, reference->plugin_id.c_str());
        validate_plugin_surface(reference->plugin, reference->instrument);
        build_parameters(*reference);
        reference->editor = false;
        reference_ = std::move(reference);
    }
    // Applies a preview edit to a private instance restored at the committed baseline.
    bool reproduces(const DeviceParameter& edit, const DeviceState& expected, double* inverse = nullptr) {
        try {
            ensure_reference();
            const auto& plugin = reference_->plugin.plugin();
            const auto* ext = reference_->plugin.params();
            const auto found = reference_->index.find(edit.id);
            if (!ext || !ext->get_value || found == reference_->index.end()) return false;
            const auto& param = reference_->params[found->second];
            if (param.kind != ParameterKind::continuous || !std::holds_alternative<double>(edit.value)) return false;
            restore_state(*reference_, baseline_.committed());
            if (inverse) {
                double previous{};
                if (!ext->get_value(&plugin, param.clap_id, &previous) || !std::isfinite(previous)) return false;
                *inverse = previous;
                apply_parameter(*reference_, edit.id, ParameterValue{previous});
                return capture_state(*reference_) == expected;
            }
            apply_parameter(*reference_, edit.id, edit.value);
            return capture_state(*reference_) == expected;
        } catch (...) {
            return false;
        }
    }
    bool handle_plugin_resize(std::uint32_t width, std::uint32_t height) {
        if (!gui_created_ || !gui_embedded_ || resizing_from_plugin_) return false;
        if (width < 100 || height < 100 || width > 8192 || height > 8060) return false;
        resizing_from_plugin_ = true;
        plugin_width_ = width;
        plugin_height_ = height;
        setSize(std::max(static_cast<int>(width), 400), std::max(static_cast<int>(height), 100) + 60);
        resizing_from_plugin_ = false;
        layout_container();
        return true;
    }
    void process_pending_gui() {
        if (closed_pending_.exchange(false, std::memory_order_acq_rel)) {
            if (closed_destroyed_.load(std::memory_order_relaxed)) destroy_gui();
            if (close_window_) close_window_();
            return;
        }
        if (pending_resize_.exchange(false, std::memory_order_acq_rel))
            handle_plugin_resize(pending_resize_width_.load(std::memory_order_relaxed),
                                 pending_resize_height_.load(std::memory_order_relaxed));
        if (request_hide_.exchange(false, std::memory_order_acq_rel)) set_gui_visible(false);
        if (request_show_.exchange(false, std::memory_order_acq_rel)) set_gui_visible(true);
    }
    void create_gui() {
        auto& plugin = owner_->plugin.plugin();
        const auto* gui = owner_->plugin.gui();
        if (!gui || !gui->create || !gui->destroy || !gui->get_size || !gui->is_api_supported)
            throw Error(ErrorCode::missing, "The CLAP plug-in editor is unavailable");
        bool floating = false;
        if (!gui->is_api_supported(&plugin, CLAP_WINDOW_API_WIN32, false) ||
            !gui->create(&plugin, CLAP_WINDOW_API_WIN32, false)) {
            floating = true;
            if (!gui->is_api_supported(&plugin, CLAP_WINDOW_API_WIN32, true) ||
                !gui->create(&plugin, CLAP_WINDOW_API_WIN32, true))
                throw Error(ErrorCode::missing, "The CLAP plug-in could not open its editor");
        }
        gui_created_ = true;
        gui_floating_ = floating;
        gui_embedded_ = !floating;
        double scale = 1.0;
        if (const auto dc = GetDC(host_hwnd_)) {
            const auto dpi = GetDeviceCaps(dc, LOGPIXELSX);
            ReleaseDC(host_hwnd_, dc);
            if (dpi > 0) scale = static_cast<double>(dpi) / 96.0;
        }
        if (gui->set_scale) gui->set_scale(&plugin, scale);
        std::uint32_t width{500}, height{260};
        if (!gui->get_size(&plugin, &width, &height) || !width || !height) {
            destroy_gui();
            throw Error(ErrorCode::missing, "The CLAP plug-in editor reported an invalid size");
        }
        plugin_width_ = std::clamp(width, 100u, 8192u);
        plugin_height_ = std::clamp(height, 100u, 8060u);
        if (floating) {
            clap_window_t transient{};
            transient.api = CLAP_WINDOW_API_WIN32;
            transient.win32 = host_hwnd_;
            if (gui->set_transient && !gui->set_transient(&plugin, &transient)) {
                destroy_gui();
                throw Error(ErrorCode::missing, "The CLAP plug-in rejected its floating editor window");
            }
            if (gui->suggest_title) gui->suggest_title(&plugin, owner_->name.c_str());
        } else {
            if (!gui->set_parent) {
                destroy_gui();
                throw Error(ErrorCode::missing, "The CLAP plug-in cannot embed its editor window");
            }
            container_ = CreateWindowExW(0, L"STATIC", nullptr, WS_CHILD | WS_CLIPCHILDREN | WS_VISIBLE,
                                         0, 0, static_cast<int>(plugin_width_), static_cast<int>(plugin_height_),
                                         host_hwnd_, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!container_) {
                destroy_gui();
                throw Error(ErrorCode::io, "Could not create the plug-in editor container");
            }
            clap_window_t parent{};
            parent.api = CLAP_WINDOW_API_WIN32;
            parent.win32 = container_;
            if (!gui->set_parent(&plugin, &parent)) {
                destroy_gui();
                throw Error(ErrorCode::missing, "The CLAP plug-in rejected the editor window container");
            }
        }
    }
    void destroy_gui() {
        if (!gui_created_) return;
        if (owner_) {
            if (const auto* gui = owner_->plugin.gui(); gui && gui->destroy)
                gui->destroy(&owner_->plugin.plugin());
        }
        gui_created_ = false;
        gui_visible_ = false;
        gui_embedded_ = false;
        gui_floating_ = false;
        if (container_) {
            DestroyWindow(container_);
            container_ = nullptr;
        }
    }
    void set_gui_visible(bool visible) {
        if (!gui_created_ || gui_visible_ == visible) return;
        if (const auto* gui = owner_->plugin.gui()) {
            if (visible) {
                if (gui->show) gui->show(&owner_->plugin.plugin());
            } else if (gui->hide) {
                gui->hide(&owner_->plugin.plugin());
            }
        }
        gui_visible_ = visible;
        if (container_) ShowWindow(container_, visible ? SW_SHOWNA : SW_HIDE);
        if (visible) layout_container();
    }
    void layout_container() {
        if (!gui_embedded_ || !container_ || !host_hwnd_) return;
        const auto screen = panel_.getScreenPosition();
        POINT point{screen.x, screen.y};
        if (!ScreenToClient(host_hwnd_, &point)) return;
        SetWindowPos(container_, nullptr, point.x, point.y, static_cast<int>(plugin_width_),
                     static_cast<int>(plugin_height_), SWP_NOZORDER | SWP_NOACTIVATE);
    }
    void stop_monitor() {
        if (monitor_processor_) {
            if (monitor_active_) {
                try { monitor_processor_->deactivate(); } catch (...) {}
            }
            monitor_processor_.reset();
        }
        monitor_active_ = false;
        monitor_rate_ = 0;
        monitor_frame_ = 0;
    }

    std::shared_ptr<ClapOwner> owner_;
    bool instrument_{};
    Bridge* bridge_{};
    HWND host_hwnd_{}, container_{};
    std::function<void(juce::String)> report_;
    std::function<void()> close_window_;
    std::unique_ptr<ClapOwner> reference_;
    std::unique_ptr<RetainedProcessor> monitor_processor_;
    bool monitor_active_{};
    unsigned monitor_rate_{};
    std::uint64_t monitor_frame_{};
    presentation::Baseline baseline_;
    presentation::Edits edits_;
    DeviceState last_state_;
    std::vector<double> last_values_;
    bool silent_{}, blocked_{}, awaiting_{};
    std::uint64_t changes_{}, observed_{};
    int quiet_{};
    int single_{-1};
    int requested_{};
    ParameterValue single_value_{};
    ::kj::ParameterSink last_sink_;
    std::optional<DeviceParameter> last_edit_;
    std::optional<DeviceParameter> rollback_;
    bool rollback_verified_{};
    bool gui_created_{}, gui_visible_{}, gui_embedded_{}, gui_floating_{};
    bool presented_{}, laying_out_{}, resizing_from_plugin_{};
    std::uint32_t plugin_width_{500}, plugin_height_{260};
    std::atomic<bool> pending_resize_{}, request_show_{}, request_hide_{};
    std::atomic<std::uint32_t> pending_resize_width_{}, pending_resize_height_{};
    std::atomic<bool> closed_pending_{}, closed_destroyed_{};
    juce::Component panel_;
    juce::TextButton apply_{"Apply to track"}, preview_{"Apply and audition"};
    juce::Label status_;
};

} // namespace

bool probe_clap_editor(ClapOwner& owner, const DeviceState& state) {
    try {
        if (!owner.editor) return false;
        restore_state(owner, state);
        const auto* gui = owner.plugin.gui();
        if (!gui || !gui->create || !gui->destroy || !gui->is_api_supported) return false;
        const auto& plugin = owner.plugin.plugin();
        const bool floating = !gui->is_api_supported(&plugin, CLAP_WINDOW_API_WIN32, false);
        if (!gui->is_api_supported(&plugin, CLAP_WINDOW_API_WIN32, floating)) return false;
        if (!gui->create(&plugin, CLAP_WINDOW_API_WIN32, floating)) return false;
        gui->destroy(&plugin);
        return true;
    } catch (...) {
        return false;
    }
}

int run_editor_window(std::shared_ptr<ClapOwner> owner, const juce::String& name, const DeviceState& state,
                      const ::kj::hosting::Start& start, ::kj::hosting::Shared& startup, HANDLE mapping,
                      HANDLE request, HANDLE reply) {
    presentation::Mapping view(mapping);
    auto& box = *view.data;
    const auto main = reinterpret_cast<HWND>(box.main_window);
    DWORD pid{};
    check(!main || (GetWindowThreadProcessId(main, &pid) && pid == start.parent), "Invalid desktop window");
    window_detail::HostWindow window(name);
    const auto hwnd = window_detail::native(window);
    auto snapshot = std::make_unique<Capture>();
    Bridge bridge;
    bridge.capture = snapshot.get();
    auto content = std::make_unique<ClapEditor>(owner, state, start.instrument != 0, bridge, hwnd,
        [&](juce::String) { snapshot->reply.failed = 1; });
    auto* editor = content.get();
    editor->set_close_window([&window] { window.closeButtonPressed(); });
    const auto width = editor->getWidth();
    const auto height = editor->getHeight();
    window.setContentOwned(content.release(), true);
    window.centreWithSize(width, height);
    const auto hwnd_now = window_detail::native(window);
    SetWindowLongPtrW(hwnd_now, GWL_EXSTYLE,
        (GetWindowLongPtrW(hwnd_now, GWL_EXSTYLE) & ~static_cast<LONG_PTR>(WS_EX_APPWINDOW)) | WS_EX_TOOLWINDOW);
    box.editor_window = reinterpret_cast<U64>(hwnd_now);
    startup.ready = {::kj::hosting::header<::kj::hosting::Ready>(::kj::hosting::Kind::ready, 1),
                     start.instrument ? 0u : 2u, 2, 0, 0, 0};
    check(SetEvent(reply) != 0, "Editor ready signal failed");

    U64 serial{};
    bool shown{};
    std::optional<window_detail::Input> input(std::in_place, hwnd_now, bridge.touch);
    window_detail::Pump pump;
    pump.request = request;
    pump.dispatch = [&] {
        const auto command = box.command;
        const auto action = presentation::action_of(command, bridge.epoch, ++serial);
        auto& result = snapshot->reply;
        result = {};
        input->look();
        bridge.begin(command);
        result.request = command.request;
        result.version = presentation::protocol;
        result.bytes = sizeof(Capture);
        if (action == Action::front) {
            shown = true;
            window.setVisible(true);
            window.toFront(true);
            editor->front();
        } else if (action == Action::restore) {
            const auto update = std::make_unique<presentation::Restore>(box.restore);
            presentation::require_frame(update->bytes >= 120 && update->bytes <= update->preset.size() &&
                                        update->count <= update->overrides.size());
            DeviceState next{state.type, state.schema};
            next.opaque = std::vector<std::uint8_t>(update->preset.begin(), update->preset.begin() + update->bytes);
            for (U32 i = 0; i < update->count; ++i) {
                const auto& item = update->overrides[i];
                next.parameters.push_back({std::string(::kj::hosting::read_text(item.id)),
                                           ::kj::hosting::decode(item.value)});
            }
            validate_device_state(next);
            bridge.epoch = command.request.epoch;
            editor->restore(next);
        } else {
            try {
                if (action == Action::differs) result.changed = editor->differs();
                if (action == Action::checkpoint) editor->synchronize();
                if (action == Action::service) {
                    bridge.tick();
                    if (!start.instrument) {
                        ::kj::EditorSession monitor;
                        monitor.monitor = [editor](std::span<const float> left, std::span<const float> right,
                                                   unsigned rate) { editor->monitor(left, right, rate); };
                        box.monitor.drain(monitor);
                    }
                }
            } catch (const std::exception&) {
                if (result.proposal.serial) throw;
                result.failed = 1;
            }
        }
        if (shown) {
            window_detail::follow(main, hwnd_now);
            editor->visibility(IsWindowVisible(hwnd_now));
        }
        result.pending = bridge.pending();
        result.closing = std::exchange(window.closing, false);
        if (result.preset_bytes) std::copy_n(snapshot->preset.begin(), result.preset_bytes, box.capture.preset.begin());
        box.capture.reply = result;
        check(SetEvent(reply) != 0, "Editor response failed");
        return action == Action::close;
    };
    pump.run(hwnd_now);
    input.reset();
    window.clearContentComponent();
    return 0;
}
} // namespace kj::clap
