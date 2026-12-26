#pragma once

#include "editor_protocol.hpp"
#include "effect_channel.hpp"
#include <future>
#include <thread>

namespace kj::vst3::isolation::presentation {
// A dedicated mapping. Only startup and the request/reply events are shared
// with the processor launcher. Neither endpoint uses an audio block as a command.
struct Restore {
    U32 bytes, count;
    std::array<std::uint8_t, device_max_opaque> preset;
    std::array<Override, device_max_parameters> overrides;
};
struct MonitorBlock {
    U32 rate, frames;
    Stereo samples;
};
// Single producer and consumer, with process-shared lock-free counters.
// Each side owns its index. A stalled presentation loses meter data only.
struct Monitor {
    U32 written, read;
    std::array<MonitorBlock, 32> blocks;
    static_assert(std::atomic_ref<U32>::is_always_lock_free);
    void push(std::span<const float> left, std::span<const float> right, U32 rate) {
        if (rate < 8000 || rate > 384000 || left.size() != right.size()) return;
        auto next = std::atomic_ref(written).load(std::memory_order_relaxed);
        while (!left.empty()) {
            if (next - std::atomic_ref(read).load(std::memory_order_acquire) >= blocks.size()) return;
            auto& block = blocks[next % blocks.size()];
            const auto count = std::min<std::size_t>(left.size(), frames_limit);
            block.rate = rate;
            block.frames = static_cast<U32>(count);
            std::copy_n(left.begin(), count, block.samples.left.begin());
            std::copy_n(right.begin(), count, block.samples.right.begin());
            std::atomic_ref(written).store(++next, std::memory_order_release);
            left = left.subspan(count);
            right = right.subspan(count);
        }
    }
    void drain(const EditorSession& session) {
        auto next = std::atomic_ref(read).load(std::memory_order_relaxed);
        const auto count = std::atomic_ref(written).load(std::memory_order_acquire) - next;
        require_frame(count <= blocks.size());
        for (U32 i = 0; i < count; ++i) {
            const auto block = blocks[next % blocks.size()];
            std::atomic_ref(read).store(++next, std::memory_order_release);
            require_frame(block.rate >= 8000 && block.rate <= 384000 && block.frames && block.frames <= frames_limit);
            session.monitor(std::span(block.samples.left).first(block.frames),
                            std::span(block.samples.right).first(block.frames), block.rate);
        }
    }
};
struct Bridge {
    std::function<void(const Command&)> begin;
    std::function<void()> tick;
    std::function<bool()> pending;
    Capture* capture{};
    U64 epoch{1};
};
struct Mailbox {
    U64 main_window, editor_window;
    Command command;
    Capture capture;
    Restore restore;
    Monitor monitor;
};
struct Mapping {
    explicit Mapping(HANDLE handle) : data(static_cast<Mailbox*>(
        MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Mailbox)))) {
        check(data != nullptr, "Cannot map plug-in editor controls");
    }
    Mapping(const Mapping&) = delete;
    ~Mapping() { UnmapViewOfFile(data); }
    Mailbox* data;
};

// Whether a top-level window is above another one. The bound guards against an order that changes meanwhile.
inline bool is_above(HWND window, HWND other) {
    auto h = GetWindow(other, GW_HWNDPREV);
    for (int i = 0; h && i < 4096; ++i, h = GetWindow(h, GW_HWNDPREV))
        if (h == window) return true;
    return false;
}
inline bool has_foreground(DWORD process) {
    DWORD owner{};
    const auto window = GetForegroundWindow();
    return window && GetWindowThreadProcessId(window, &owner) && owner == process;
}

struct Connection {
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0, sizeof(Mailbox), nullptr)};
    Mapping view{mapping.value};
    Peer peer;
    Link link;
    HWND window{}, desktop{};
    int permit{1}; // TEMPORARY measurement: 0 none, 1 grant, 2 grant and direct
    mutable int granted{-1}, direct{-1};
    explicit Connection(const ScanEntry& entry, const DeviceState& state, HWND main)
        : peer(entry, state, ProcessorSetup{48000, frames_limit, 2, false}, false, false, true,
               initialize(main)) {}

    // Called on the launch worker. Resume does not wait for vendor code.
    HANDLE initialize(HWND main) {
        desktop = main;
        view.data->main_window = reinterpret_cast<U64>(main);
        return mapping.value;
    }

    bool ready() {
        if (window) return true;
        const auto result = peer.wait(0, 0);
        if (result == WAIT_TIMEOUT) return false;
        check(result == WAIT_OBJECT_0, "Plug-in editor exited while opening");
        const auto handle = reinterpret_cast<HWND>(view.data->editor_window);
        DWORD pid{};
        check(handle && GetWindowThreadProcessId(handle, &pid) && pid == peer.local->child &&
              valid(peer.view.data->ready, *peer.local), "Invalid plug-in editor window");
        window = handle;
        return true;
    }
    void submit(Action action) {
        check(window != nullptr, "Plug-in editor is still opening");
        allow_front(action);
        view.data->command = link.begin(action);
        check(SetEvent(peer.send0.value) != 0, "Could not signal the plug-in editor");
    }
    // Windows lets a process bring its window to the front only with permission, which the editor loses when another
    // application gets the input. KJ has the foreground at this moment and passes it on, without touching the window (#238).
    void allow_front(Action action) const {
        if (!permit) return;
        if (desktop && has_foreground(GetCurrentProcessId()) && (action == Action::front || !is_above(window, desktop)))
            granted = AllowSetForegroundWindow(peer.local->child) ? 1 : static_cast<int>(GetLastError()) * 10;
        if (permit == 2 && action == Action::front) direct = SetForegroundWindow(window) != 0;
    }
};

// The future never joins on destruction. Cancelling an opening drops its
// result on the worker. No window is shown until an explicit front request.
using Opening = std::future<std::unique_ptr<Connection>>;
inline Opening launch(ScanEntry entry, DeviceState state, HWND main) {
    std::packaged_task<std::unique_ptr<Connection>()> task(
        [entry = std::move(entry), state = std::move(state), main] {
            return std::make_unique<Connection>(entry, state, main);
        });
    auto result = task.get_future();
    std::thread(std::move(task)).detach();
    return result;
}

// Never wait for vendor destructors on the owner thread. Retain the job and
// reservation until graceful shutdown or forced cleanup after explicit close.
inline void retire(std::unique_ptr<Connection> connection) {
    if (!connection) return;
    std::thread([c = std::move(connection)] {
        try {
            if (c->window && !c->link.busy() && !c->link.needs_restore()) {
                c->submit(Action::close);
                WaitForSingleObject(c->peer.process.value, 500);
            }
        } catch (...) {} // Peer always reaps a surviving job.
    }).detach();
}

EditorSession open(const ScanEntry&, const DeviceState&, HWND,
    std::function<void(const DeviceState&, const std::optional<DeviceParameter>&)>,
    std::function<void(DeviceState, std::optional<DeviceParameter>)>, std::function<void()>,
    std::function<void(juce::String)>);

int run_window(Host&, const juce::String&, const DeviceState&, const Start&, Shared&, HANDLE mapping, HANDLE request, HANDLE reply);
} // namespace kj::vst3::isolation::presentation
