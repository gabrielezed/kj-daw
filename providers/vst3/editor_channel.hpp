#pragma once

#include "editor_protocol.hpp"
#include "effect_channel.hpp"
#include <future>
#include <thread>

namespace kj::vst3::isolation::presentation {
// A dedicated mapping. Only startup and the request/reply events are shared
// with the processor launcher. Neither endpoint uses an audio block as a command.
struct Mailbox {
    U64 main_window, editor_window;
    Command command;
    Capture capture;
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

struct Connection {
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0, sizeof(Mailbox), nullptr)};
    Mapping view{mapping.value};
    Peer peer;
    Link link;
    HWND window{};
    explicit Connection(const ScanEntry& entry, const DeviceState& state, HWND main)
        : peer(entry, state, ProcessorSetup{48000, frames_limit, 2, false}, false, false, true,
               initialize(main)) {}

    // Called on the launch worker. Resume does not wait for vendor code.
    HANDLE initialize(HWND main) {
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
        view.data->command = link.begin(action);
        check(SetEvent(peer.send0.value) != 0, "Could not signal the plug-in editor");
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

int run_window(Host&, const DeviceState&, const Start&, Shared&, HANDLE mapping, HANDLE request, HANDLE reply);
} // namespace kj::vst3::isolation::presentation
