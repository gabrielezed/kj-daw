#include "editor_channel.hpp"
#include "../common/editor_window.hpp"

namespace kj::vst3::isolation::presentation {
namespace {
namespace window_detail = ::kj::hosting::presentation::window_detail;
using Window = window_detail::HostWindow;
using window_detail::native;
using window_detail::follow;
using window_detail::Input;
using window_detail::Pump;
} // namespace

int run_window(Host& host, const juce::String& name, const DeviceState& state, const Start& start,
               ::kj::hosting::Shared& startup, HANDLE mapping, HANDLE request, HANDLE reply) {
    Mapping view(mapping);
    auto& box = *view.data;
    const auto main = reinterpret_cast<HWND>(box.main_window);
    DWORD pid{};
    check(!main || (GetWindowThreadProcessId(main, &pid) && pid == start.parent), "Invalid desktop window");
    Window window(name);
    auto snapshot = std::make_unique<Capture>();
    Bridge bridge;
    bridge.capture = snapshot.get();
    auto content = host.make_editor(state, {}, start.instrument ? std::function<void()>([] {}) : nullptr,
        [&](auto) { snapshot->reply.failed = 1; }, &bridge);
    window.setContentOwned(content.first.release(), true);
    window.centreWithSize(window.getWidth(), window.getHeight());
    const auto hwnd = native(window);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE,
        (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & ~static_cast<LONG_PTR>(WS_EX_APPWINDOW)) | WS_EX_TOOLWINDOW);
    box.editor_window = reinterpret_cast<U64>(hwnd);
    startup.ready = {header<Ready>(Kind::ready, 1), start.instrument ? 0u : 2u, 2, 0, 0, 0};
    check(SetEvent(reply) != 0, "Editor ready signal failed");

    U64 serial{};
    bool shown{};
    std::optional<Input> input(std::in_place, hwnd, bridge.touch);
    Pump pump;
    pump.request = request;
    pump.dispatch = [&] {
        const auto command = box.command;
        const auto action = action_of(command, bridge.epoch, ++serial);
        auto& result = snapshot->reply;
        result = {};
        input->look();
        bridge.begin(command);
        result.request = command.request;
        result.version = protocol;
        result.bytes = sizeof(Capture);
        if (action == Action::front) {
            shown = true;
            window.setVisible(true);
            window.toFront(true);
        } else if (action == Action::restore) {
            const auto update = std::make_unique<Restore>(box.restore);
            require_frame(update->bytes >= 120 && update->bytes <= update->preset.size() &&
                          update->count <= update->overrides.size());
            DeviceState next{state.type, state.schema};
            next.opaque = std::vector<std::uint8_t>(update->preset.begin(), update->preset.begin() + update->bytes);
            for (U32 i = 0; i < update->count; ++i) {
                const auto& item = update->overrides[i];
                next.parameters.push_back({std::string(read_text(item.id)), decode(item.value)});
            }
            validate_device_state(next);
            bridge.epoch = command.request.epoch;
            content.second.restore(next);
        } else {
            try {
                if (action == Action::differs) result.changed = content.second.differs();
                if (action == Action::checkpoint) content.second.checkpoint();
                if (action == Action::service) {
                    bridge.tick();
                    if (!start.instrument) box.monitor.drain(content.second);
                }
            } catch (const std::exception&) {
                if (result.proposal.serial) throw;
                result.failed = 1;
            }
        }
        if (shown) follow(main, hwnd);
        result.pending = bridge.pending();
        result.closing = std::exchange(window.closing, false);
        if (result.preset_bytes) std::copy_n(snapshot->preset.begin(), result.preset_bytes, box.capture.preset.begin());
        box.capture.reply = result;
        check(SetEvent(reply) != 0, "Editor response failed");
        return action == Action::close;
    };
    pump.run(hwnd);
    input.reset();
    window.clearContentComponent();
    return 0;
}
} // namespace kj::vst3::isolation::presentation
