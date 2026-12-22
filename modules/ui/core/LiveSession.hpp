#pragma once

#include "WorkspaceState.hpp"
#include <kj/audio_jobs.hpp>
#include <kj/local_pipe.hpp>
#include <juce_core/juce_core.h>

#include <chrono>
#include <deque>
#include <mutex>
#include <optional>

namespace kj::ui {

class Transport;

// The GUI and this gateway share WorkspaceState on the JUCE message thread.
class LiveSession {
public:
    // How long the musician has to answer a connection or audio import request.
    static constexpr std::chrono::minutes approval_window{5};

    struct Pairing {
        std::string ticket, label;
        std::uint32_t pid;
        unsigned scopes{};
        juce::String scope_description() const;
    };

    struct ImportRequest {
        std::string id;
        std::string label;
        std::uint32_t pid{};
        struct File {
            std::string path;
            std::uint64_t bytes{};
            std::string format;
            std::string name;
        };
        std::vector<File> files; // One request, answered as a whole.
        std::uint64_t bytes() const;
    };

    LiveSession(WorkspaceState& workspace, Transport& controller);
    ~LiveSession();
    void start();
    void stop();
    void tick();
    void revoke();
    bool drained() const { return audio.idle(); }
    void decide(const std::string& ticket, bool allow, bool write);
    std::optional<Pairing> pending() const;
    void decide_import(const std::string& id, bool allow);
    std::optional<ImportRequest> pending_import() const;
    juce::String status() const;
    juce::StringArray connections() const;
    bool enabled() const { return bool(pipe); }

#ifdef KJ_ENABLE_LIVE_VERIFICATION
    void advance_grant_clock(std::chrono::minutes elapsed) { grant_clock_offset += elapsed; }
#endif

private:
    using Clock = std::chrono::steady_clock;
    struct Request;
    struct Exchange;
    struct PendingImport;
    struct ImportOutcome {
        std::string id;
        std::string owner;
        std::string state;
        std::string error_code;
        std::string error_message;
        juce::var result;
        juce::var error_details{};
    };
    struct Grant {
        Pairing client;
        Clock::time_point expires;
        unsigned scopes;
        std::uint64_t last_write{};
        std::string last_request;
        juce::var last_response;
        std::uint64_t last_runtime{};
        std::string runtime_request;
        juce::var runtime_response;
        std::uint64_t last_audio{};
        std::string audio_request;
        juce::var audio_response;
        std::uint64_t serial{}; // Owns this grant's named undo steps.
    };
    struct LostGrant { std::string ticket; const char* reason; };

    WorkspaceState& state;
    Transport& transport;
    std::uint64_t generation{};
    std::string session_id;
    std::uint64_t grant_serial{};
    std::optional<Pairing> pairing;
    Clock::time_point pairing_deadline{};
    std::unique_ptr<PendingImport> import_request;
    Clock::time_point import_deadline{};
    std::deque<ImportOutcome> import_outcomes;
    std::vector<Grant> grants;
    std::deque<LostGrant> lost;
    std::mutex mailbox_lock;
    std::shared_ptr<Exchange> mailbox;
    AudioJobs audio;
    // Destroy the pipe before the mailbox and job service it can access.
    std::unique_ptr<platform::LocalPipe> pipe;

#ifdef KJ_ENABLE_LIVE_VERIFICATION
    std::chrono::minutes grant_clock_offset{};
#endif
    Clock::time_point grant_now() const;

    void synchronize();
    void remember_loss(const std::string& ticket, const char* reason);
    void record_import_outcome(ImportOutcome outcome);
    // Decodes one approved file per call so clients can keep polling, then commits all of them as one revision.
    void advance_import();
    void drop_imports_for(const std::string& owner);
    std::string receive(std::string, std::uint32_t, const platform::LocalPipe::Cancelled&);
    juce::var dispatch(const Request&);
    juce::var history_result(const Request&, unsigned scopes);
    juce::var dispatch_audio(const Request&, Grant&);
};

} // namespace kj::ui
