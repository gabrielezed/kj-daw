#pragma once

#include "isolation.hpp"
#include <atomic>
#include <optional>

// One outstanding exchange per window. The owner sends a tick or a barrier,
// the window answers with status and at most one immutable capture. The next
// request carries the verdict. Never retain references into shared memory.
namespace kj::hosting::presentation {
inline constexpr U32 protocol = 3;
enum class Action : U32 { service = 1, differs, checkpoint, restore, front, close };
enum class Verdict : U32 { none, accept, refuse };

struct Ticket {
    U64 epoch, serial;
    bool operator==(const Ticket&) const = default;
};
struct Decision {
    Ticket proposal;
    U32 verdict, reserved;
};
struct Command {
    Ticket request;
    Decision decision;
    U32 version, bytes, action, reserved;
};
struct Reply {
    Ticket request;
    Ticket proposal;
    U32 version, bytes, pending, changed, failed, closing, audition, cancel;
    U32 preset_bytes, parameter_bytes;
    // Typed preview value and verified inverse for the current single parameter edit.
    U32 value_kind, revert_kind, revert_present, reserved;
    std::array<char, 96> parameter;
    double value, revert;
};
struct Capture {
    Reply reply;
    std::array<std::uint8_t, device_max_opaque> preset;
};
struct Bridge {
    std::function<void(const Command&)> begin;
    std::function<void()> tick;
    std::function<bool()> pending;
    std::function<void()> touch; // The musician used the window.
    Capture* capture{};
    U64 epoch{1};
};
static_assert(sizeof(Command) == 56 && sizeof(Reply) == 200);
static_assert(std::is_trivially_copyable_v<Command> && std::is_trivially_copyable_v<Capture>);

inline bool valid_parameter_encoding(double scalar, U32 kind) noexcept {
    if (!std::isfinite(scalar) || kind > static_cast<U32>(ParameterKind::choice)) return false;
    if (kind == static_cast<U32>(ParameterKind::boolean)) return scalar == 0 || scalar == 1;
    if (kind == static_cast<U32>(ParameterKind::integer) || kind == static_cast<U32>(ParameterKind::choice))
        return std::floor(scalar) == scalar && scalar >= static_cast<double>(INT32_MIN) &&
               scalar <= static_cast<double>(INT32_MAX);
    return true;
}
inline ParameterValue decode_editor_value(double scalar, U32 kind) {
    if (!valid_parameter_encoding(scalar, kind))
        throw Error(ErrorCode::format, "Invalid plug-in editor parameter value");
    switch (static_cast<ParameterKind>(kind)) {
    case ParameterKind::boolean: return scalar != 0;
    case ParameterKind::integer:
    case ParameterKind::choice: return static_cast<std::int32_t>(scalar);
    case ParameterKind::continuous: return scalar;
    }
    throw Error(ErrorCode::format, "Invalid plug-in editor parameter value");
}

inline void require_frame(bool ok) {
    if (!ok) throw Error(ErrorCode::format, "Invalid plug-in editor exchange");
}

inline Action action_of(const Command& command, U64 epoch, U64 serial) {
    const auto action = static_cast<Action>(command.action);
    const auto& d = command.decision;
    require_frame(command.version == protocol && command.bytes == sizeof(Command) &&
        !command.reserved && action >= Action::service && action <= Action::close &&
        command.request.serial == serial && serial &&
        (action == Action::restore ? command.request.epoch > epoch : command.request.epoch == epoch) &&
        !d.reserved && d.verdict <= static_cast<U32>(Verdict::refuse) &&
        (d.verdict ? d.proposal.epoch == epoch && d.proposal.serial && d.proposal.serial < serial
                   : d.proposal == Ticket{}));
    return action;
}

inline void validate(const Reply& r, const Command& sent, bool instrument) {
    const bool proposes = r.proposal != Ticket{};
    require_frame(r.version == protocol && r.bytes == sizeof(Capture) && r.request == sent.request &&
        r.pending <= 1 && r.changed <= 1 && r.failed <= 1 && r.closing <= 1 &&
        r.audition <= 1 && r.cancel <= 1 &&
        (proposes ? r.proposal == r.request && r.preset_bytes >= 120 && r.preset_bytes <= device_max_opaque
                  : !r.preset_bytes) &&
        (!r.changed || sent.action == static_cast<U32>(Action::differs)) &&
        (!proposes || sent.action == static_cast<U32>(Action::service) ||
                      sent.action == static_cast<U32>(Action::checkpoint)) &&
        (!r.failed || (!proposes && !r.audition && !r.parameter_bytes)) &&
        !r.reserved && r.revert_present <= 1 &&
        (!r.revert_present ? r.revert == 0 && r.revert_kind == 0
                           : r.parameter_bytes && valid_parameter_encoding(r.revert, r.revert_kind)) &&
        (!r.audition || instrument) && r.parameter_bytes <= r.parameter.size() &&
        (r.parameter_bytes ? instrument && !r.cancel && (proposes || r.pending) &&
            valid_device_id({r.parameter.data(), r.parameter_bytes}) &&
            valid_parameter_encoding(r.value, r.value_kind)
                         : r.value == 0 && r.value_kind == 0));
}

// Presentation owner only. A refusal also pins an unannounced internal edit
// (its notification counter can equal the accepted counter).
class Baseline {
    struct Pending {
        Ticket ticket;
        U64 notifications;
        DeviceState capture;
    };
    DeviceState state;
    U64 epoch{1}, accepted{};
    std::optional<Pending> pending;
    bool refused{};
public:
    Baseline() = default;
    explicit Baseline(DeviceState initial) : state(std::move(initial)) {}
    const DeviceState& committed() const { return state; }
    bool dirty(U64 notifications) const { return refused || pending || notifications != accepted; }
    bool newer(U64 notifications) const { return pending && pending->notifications != notifications; }
    void propose(Ticket ticket, U64 notifications, DeviceState capture) {
        require_frame(!pending && ticket.epoch == epoch && ticket.serial && capture.type == state.type &&
                      capture.schema == state.schema && capture.parameters.empty() && capture.audio_bindings.empty() &&
                      capture.opaque.size() >= 120 && capture.opaque.size() <= device_max_opaque);
        pending.emplace(Pending{ticket, notifications, std::move(capture)});
    }
    void settle(const Decision& answer) {
        require_frame(!answer.reserved);
        if (!pending) {
            require_frame(answer.proposal == Ticket{} && !answer.verdict);
            return;
        }
        require_frame(answer.proposal == pending->ticket &&
            (answer.verdict == static_cast<U32>(Verdict::accept) || answer.verdict == static_cast<U32>(Verdict::refuse)));
        refused = answer.verdict == static_cast<U32>(Verdict::refuse);
        if (!refused) {
            state = std::move(pending->capture);
            accepted = pending->notifications;
        }
        pending.reset();
    }
    void unchanged(U64 notifications) {
        require_frame(!pending);
        accepted = notifications;
        refused = false;
    }
    void restore(U64 next, U64 notifications, DeviceState capture) {
        require_frame(next > epoch);
        epoch = next;
        pending.reset();
        state = std::move(capture);
        unchanged(notifications);
    }
};

// Tells the edits of the musician from what a plug-in changes by itself, such as its window state when it opens (ADR-125).
// An edit needs a cause: input in the window or a parameter gesture. Without it, a new state is remembered as the
// plug-in's own and the project stays as it is.
class Edits {
    std::atomic<bool> cause{};
    std::optional<DeviceState> own;
public:
    void touch() { cause.store(true); } // Any thread
    bool touched() const { return cause.load(); }
    // Presentation owner only from here.
    bool changed(const DeviceState& current, const DeviceState& committed) {
        if (current == committed) {
            own.reset();
            return false;
        }
        if (!touched()) {
            own = current;
            return false;
        }
        return !own || current != *own;
    }
    void saved() { own.reset(); }
    void restart(bool touched) {
        own.reset();
        cause.store(touched);
    }
};

// Workspace owner only. Invalidate *before* scheduling a restore, including
// while an earlier service tick is still inside a vendor call.
class Link {
    U64 epoch{1}, serial{};
    Decision answer{};
    std::optional<Command> sent;
    bool restoring{}, expired{}, pending{};
public:
    bool busy() const { return sent.has_value(); }
    bool dirty() const { return pending; }
    bool needs_restore() const { return restoring; }
    void invalidate() {
        require_frame(epoch != UINT64_MAX);
        ++epoch;
        restoring = true;
        pending = false;
    }
    void timeout() {
        require_frame(busy());
        expired = true;
        pending = true;
    }
    Command begin(Action action) {
        require_frame(!busy() && serial != UINT64_MAX && restoring == (action == Action::restore));
        sent = Command{{epoch, ++serial}, answer, protocol, sizeof(Command), static_cast<U32>(action), 0};
        answer = {};
        expired = false;
        restoring = false;
        return *sent;
    }

    // The caller must pass a private snapshot. Validate provider identity,
    // preset and parameter metadata in commit before publishing anything.
    template<class Commit>
    bool receive(const Capture& snapshot, bool instrument, Commit&& commit) {
        require_frame(busy());
        const auto& r = snapshot.reply;
        validate(r, *sent, instrument);
        sent.reset();
        const bool current = !expired && epoch == r.request.epoch;
        if (r.proposal != Ticket{}) {
            answer = {r.proposal, static_cast<U32>(Verdict::refuse), 0};
            if (!current) return false;
            pending = true;
            commit(std::span(snapshot.preset).first(r.preset_bytes));
            answer.verdict = static_cast<U32>(Verdict::accept);
        }
        if (current) pending = r.pending || r.failed || r.changed;
        return current;
    }
};
} // namespace kj::hosting::presentation
