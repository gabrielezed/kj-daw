#pragma once

namespace kj {

// Best-effort real-time priority for one helper thread. The attempt runs once at thread startup,
// never inside the audio callback; a refused request is reported by raised() and is not fatal.
class RealtimeThreadPriority {
public:
    RealtimeThreadPriority() noexcept;
    ~RealtimeThreadPriority();
    RealtimeThreadPriority(const RealtimeThreadPriority&) = delete;
    RealtimeThreadPriority& operator=(const RealtimeThreadPriority&) = delete;
    bool raised() const noexcept { return raised_; }

private:
    void* native_{};
    bool raised_{};
};

} // namespace kj
