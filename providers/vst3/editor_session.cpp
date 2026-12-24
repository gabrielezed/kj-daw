#include "editor_channel.hpp"

namespace kj::vst3::isolation::presentation {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr auto barrier_limit = 100ms;

struct Session {
    Opening opening;
    std::unique_ptr<Connection> child;
    std::unique_ptr<Capture> snapshot = std::make_unique<Capture>();
    std::optional<DeviceState> update;
    std::optional<DeviceParameter> rollback;
    DeviceState initial;
    bool instrument{}, show{true}, closing{}, ended{};
    EditorPhase phase{EditorPhase::opening};
    Clock::time_point started{Clock::now()};
    std::function<void(const DeviceState&, const std::optional<DeviceParameter>&)> validate_state;
    std::function<void(DeviceState, std::optional<DeviceParameter>)> commit;
    std::function<void()> audition;
    std::function<void(juce::String)> report;
    ParameterSink sink;

    ~Session() { end(); }
    void end() {
        if (ended) return;
        ended = true;
        if (opening.valid()) {
            std::thread([pending = std::move(opening)]() mutable {
                try { pending.get(); } catch (...) {}
            }).detach();
        }
        retire(std::move(child));
    }
    void fault(juce::String reason) {
        if (ended) return;
        end();
        phase = EditorPhase::failed;
        if (sink) sink({}, 0.0);
        report(reason + ". Uncommitted edits in this editor were lost.");
    }
    bool alive() {
        if (ended) return false;
        if (child && WaitForSingleObject(child->peer.process.value, 0) != WAIT_TIMEOUT) {
            fault("Plug-in editor exited");
            return false;
        }
        return true;
    }
    bool dirty() const {
        return !ended && (phase == EditorPhase::unresponsive || (child && child->link.dirty()));
    }
    void submit(Action action) {
        if (action == Action::restore) {
            auto& out = child->view.data->restore;
            const auto& state = *update;
            out.bytes = static_cast<U32>(state.opaque.size());
            std::ranges::copy(state.opaque.view(), out.preset.begin());
            out.count = 0;
            for (const auto& parameter : state.parameters) {
                auto& item = out.overrides[out.count++];
                item = {};
                std::ranges::copy(parameter.id, item.id.begin());
                item.value = std::visit([](auto value) {
                    const auto kind = std::is_same_v<decltype(value), bool> ? ParameterKind::boolean :
                        std::is_same_v<decltype(value), double> ? ParameterKind::continuous : ParameterKind::integer;
                    return Value{static_cast<double>(value), static_cast<U32>(kind)};
                }, parameter.value);
            }
            update.reset();
        }
        started = Clock::now();
        child->submit(action);
    }
    void restore(const DeviceState& state) {
        if (ended) return;
        validate_device_state(state);
        require_frame(state.type == initial.type && state.schema == initial.schema);
        validate_state(state, {});
        if (sink) sink({}, 0.0);
        update = state;
        if (child) child->link.invalidate();
    }

    // One deadline includes draining an outstanding tick, any queued restore
    // and the fresh capture. Dirty status alone never authorizes a boundary.
    bool receive(Clock::time_point deadline, bool read_only = false) {
        const bool blocking = deadline != Clock::time_point{};
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        const auto result = child->peer.wait(0, blocking && remaining > 0 ? static_cast<DWORD>(remaining) : 0);
        if (result == WAIT_TIMEOUT) {
            if (blocking || Clock::now() - started > 500ms) phase = EditorPhase::unresponsive;
            if (blocking) {
                child->link.timeout();
                throw Error(ErrorCode::conflict, "Plug-in editor not responding. Retry or close it to discard pending edits.");
            }
            return false;
        }
        if (result != WAIT_OBJECT_0) {
            fault("Plug-in editor disconnected");
            return false;
        }
        phase = EditorPhase::open;
        const auto& shared = child->view.data->capture;
        auto& r = snapshot->reply;
        r = shared.reply;
        if (r.preset_bytes && r.preset_bytes <= snapshot->preset.size())
            std::copy_n(shared.preset.begin(), r.preset_bytes, snapshot->preset.begin());
        std::optional<DeviceParameter> edit;
        bool publishing{};
        try {
            if (r.parameter_bytes && r.parameter_bytes <= r.parameter.size())
                edit = DeviceParameter{std::string(r.parameter.data(), r.parameter_bytes), r.value};
            const auto current = child->link.receive(*snapshot, instrument, [&](auto bytes) {
                DeviceState next{initial.type, initial.schema};
                next.opaque = std::vector<std::uint8_t>(bytes.begin(), bytes.end());
                validate_state(next, edit);
                publishing = true;
                if (read_only) throw Error(ErrorCode::conflict, "Apply pending editor changes first");
                commit(std::move(next), edit);
            });
            if (!current) return true;
            if (edit && !r.proposal.serial) validate_state(initial, edit);
        } catch (...) {
            if (!publishing) fault("Invalid plug-in editor response");
            else if (sink) sink({}, 0.0);
            throw;
        }
        if (r.closing) closing = true;
        if (sink && (r.cancel || r.failed)) sink({}, 0.0);
        if (r.failed) throw Error(ErrorCode::conflict, "Cannot capture editor state. Finish the gesture and retry Apply.");
        if (r.cancel || r.proposal.serial) rollback.reset();
        if (edit && !r.proposal.serial && sink) {
            rollback.reset();
            if (sink(edit->id, edit->value) && r.revert >= 0)
                rollback = DeviceParameter{edit->id, r.revert};
        }
        if (r.audition && audition) audition();
        return true;
    }
    bool boundary(Action action) {
        if (!alive()) return false;
        if (!child || !child->window) {
            if (phase == EditorPhase::unresponsive)
                throw Error(ErrorCode::conflict, "Editor not responding during startup. Close the editor to cancel.");
            return false; // launch has not presented a window
        }
        const auto deadline = Clock::now() + barrier_limit;
        if (child->link.busy() && !receive(deadline, action == Action::differs)) return false;
        if (child->link.needs_restore()) {
            submit(Action::restore);
            if (!receive(deadline)) return false;
        }
        submit(action);
        if (!receive(deadline)) return false;
        if (action == Action::checkpoint && dirty())
            throw Error(ErrorCode::conflict, "Editor changed during capture. Retry Apply.");
        return snapshot->reply.changed || dirty();
    }
    void tick(const ParameterSink& send) {
        if (!alive()) return;
        sink = send;
        try {
            if (!child) {
                if (opening.wait_for(0ms) != std::future_status::ready) {
                    if (Clock::now() - started > 12s) phase = EditorPhase::unresponsive;
                    return;
                }
                child = opening.get();
                if (update) child->link.invalidate();
            }
            if (!child->ready()) {
                if (Clock::now() - started > 12s) phase = EditorPhase::unresponsive;
                return;
            }
            if (child->link.busy() && !receive({})) return;
            const auto action = child->link.needs_restore() ? Action::restore :
                std::exchange(show, false) ? Action::front : Action::service;
            submit(action);
        } catch (const std::exception& e) {
            if (ended) return;
            if (!child || !child->window || child->link.busy()) fault(juce::String::fromUTF8(e.what()));
            else report(juce::String::fromUTF8(e.what()));
        }
    }
};
} // namespace

EditorSession open(const ScanEntry& entry, const DeviceState& state, HWND main,
    std::function<void(const DeviceState&, const std::optional<DeviceParameter>&)> validate_state,
    std::function<void(DeviceState, std::optional<DeviceParameter>)> commit,
    std::function<void()> audition, std::function<void(juce::String)> report) {
    auto s = std::make_shared<Session>();
    s->initial = state;
    s->instrument = entry.description.isInstrument;
    s->validate_state = std::move(validate_state);
    s->commit = std::move(commit);
    s->audition = std::move(audition);
    s->report = std::move(report);
    s->opening = launch(entry, state, main);
    return {
        [s] { return s->dirty(); },
        [s] { return s->boundary(Action::differs); },
        [s] { s->boundary(Action::checkpoint); },
        [s](const ParameterSink& sink) { s->tick(sink); },
        [s](const DeviceState& next) { s->restore(next); },
        [s](std::span<const float> l, std::span<const float> r, unsigned rate) {
            if (!s->instrument && s->child && s->child->window)
                s->child->view.data->monitor.push(l, r, rate);
        },
        [s] { return s->phase; },
        [s] { s->show = true; },
        [s] { return std::exchange(s->closing, false); },
        [s] { s->end(); },
        [s] { return std::exchange(s->rollback, {}); }};
}
} // namespace kj::vst3::isolation::presentation
