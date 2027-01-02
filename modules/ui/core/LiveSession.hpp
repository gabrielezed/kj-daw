#pragma once

#include "AudioRenderTask.hpp"
#include "DeviceReader.hpp"
#include "WaveExportTask.hpp"
#include "WorkspaceState.hpp"
#include <kj/audio_jobs.hpp>
#include <kj/local_pipe.hpp>
#include <kj/script_runs.hpp>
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
    // How long the musician has to answer a connection, audio import, save or export request.
    static constexpr std::chrono::minutes approval_window{5};

    struct Pairing {
        std::string ticket, label;
        std::uint32_t pid;
        unsigned scopes{};
        std::shared_ptr<const platform::ProcessWatch> process{}; // The client that asked, if it can be observed.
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

    // A save or export that a client asked for (ADR-051). The client proposed a file name, KJ chose the folder. A preset
    // import (ADR-080) names an existing file instead.
    struct FileRequest {
        enum class Kind { save, wave, tracks, versions, preset_export, preset_import };
        std::string id;
        std::string label;
        std::uint32_t pid{};
        Kind kind{};
        std::size_t files{};        // Of an export of separate tracks or versions, whose path is a new folder. Zero for one file.
        std::filesystem::path path; // Proposed destination, free when the request arrived, or the file to import.
        bool new_folder{};          // The project was never saved, so KJ creates the folder of the path for it (ADR-094).
        std::string content;        // Section or tick range, sample format and tail of an export, or the preset and its device.
        std::vector<EditorRecord> editors{}; // Plug-in windows whose changes an export leaves out unless they are applied first.
        bool folder() const { return kind == Kind::tracks || kind == Kind::versions; } // The path is a new folder of files.
    };

    // A client whose request was refused because of open plug-in windows (#245).
    struct EditorWait {
        std::string label;
        std::vector<EditorRecord> editors;
    };

    // Provided by the workspace. The gateway itself never writes a file.
    struct FileActions {
        // Saves the project and throws on failure. With create_only an existing file is a conflict.
        std::function<void(const std::filesystem::path&, bool create_only)> save;
        // Starts an export of an immutable snapshot, or returns null while another export runs.
        std::function<std::shared_ptr<WaveExportTask>(WaveDestination, std::shared_ptr<const Project>, RenderConfig, bool replace,
                                                       const WaveExportOptions&)> export_wave;
        // The same for separate tracks in a new folder.
        std::function<std::shared_ptr<WaveExportTask>(const std::filesystem::path&, std::shared_ptr<const Project>, RenderConfig,
                                                       const TrackExportOptions&)> export_tracks;
        // The same for whole mixes of several variants.
        std::function<std::shared_ptr<WaveExportTask>(const std::filesystem::path&, std::shared_ptr<const Project>, RenderConfig,
                                                       const std::vector<VariantId>&, const WaveExportOptions&)> export_versions;
        // Starts a render of a channel into the project (ADR-075), or returns null while another render or export runs.
        std::function<std::shared_ptr<AudioRenderTask>(std::shared_ptr<const Project>, ChannelRenderRequest, RenderPlacement)> render_audio;
        std::function<bool()> exporting = [] { return false; };
        // Where the folders of new projects are created.
        std::function<std::filesystem::path()> projects_folder;
    } file_actions;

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
    // Without a chosen path the proposed destination is used and must still be free. A path chosen in the native
    // dialog may replace a file only when the musician confirmed that. Throws when the save or export cannot start.
    void decide_file(const std::string& id, bool allow, const std::filesystem::path& chosen = {}, bool replace = false);
    std::optional<FileRequest> pending_file() const;
    // Puts the changes of open plug-in windows into the project and into the waiting export of this ID.
    void apply_editors(const std::string& id);
    std::optional<EditorWait> waiting_editors() const;
    void editors_settled() { editor_wait.reset(); }
    // ADR-069: "Allow All in This Session" on the pending connection, import, save or export with this ticket or ID.
    // Answers it and stops asking about later requests of that client. A connection also receives every permission.
    void allow_all(const std::string& request);
    juce::String status() const;
    struct Connection { juce::String client, permissions; };
    std::vector<Connection> connections() const;
    bool enabled() const { return bool(pipe); }
    // MIX-013 (ADR-153): starts a phase analysis job and publishes its completed result as the shared latest result.
    // The owner is empty for a job that the musician started from the panel.
    std::string start_phase(std::shared_ptr<const Project> project, PhaseRequest request, std::string startedBy, bool agent);
    void cancel_phase(const std::string& id, const std::string& owner = {});
    AudioJobInfo phase_status(const std::string& id) const;
    // The script that a client runs now, for the footer. The musician can stop any of them.
    std::optional<script::Run> running_script() const { return scripts.active(); }
    static constexpr std::chrono::milliseconds script_shown_after{300};
    void stop_script() { scripts.cancel_active(); }

#ifdef KJ_ENABLE_LIVE_VERIFICATION
    void advance_grant_clock(std::chrono::minutes elapsed) { grant_clock_offset += elapsed; }
#endif

private:
    using Clock = std::chrono::steady_clock;
    struct Request;
    struct Exchange;
    struct PendingImport;
    struct PendingFile;
    struct RunningExport {
        std::string id, owner;
        Revision base{};
        std::shared_ptr<WaveExportTask> task;
        juce::var external{};
        juce::var left_out{}; // Plug-in windows whose changes are not in the files.
    };
    struct RunningPreset {
        std::string id, owner;
        std::filesystem::path path;
    };
    struct Bounce {
        std::string id, owner;
        Revision base{};
        std::shared_ptr<AudioRenderTask> task; // Holds its own outcome.
    };
    struct RequestOutcome {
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
        bool moment_kept{};     // KJ kept the music before the first change of this client.
        bool allow_all{};       // No confirmations, and no time limit while the client process runs (ADR-069).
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
    std::deque<RequestOutcome> import_outcomes;
    // The folder of the open project while it was never saved, once the musician let a client write there.
    std::filesystem::path home;
    std::unique_ptr<PendingFile> file_request;
    Clock::time_point file_deadline{};
    std::optional<RunningExport> running_export;
    std::optional<RunningPreset> running_preset;
    std::deque<RequestOutcome> file_outcomes;
    std::deque<Bounce> bounces;
    struct PhaseJob {
        std::string id, owner, label;
        std::shared_ptr<const Project> project;
        std::int64_t startedUnixMs{};
        bool agent{};
        std::uint64_t generation{};
    };
    std::deque<PhaseJob> phase_jobs;
    void service_phase();
    void ensure_phase_slot();
    struct WaitingEditors {
        EditorWait wait;
        std::string owner;
        bool changed{}; // The plug-in reported a change. Another one only differs from the project.
        Clock::time_point until;
    };
    std::optional<WaitingEditors> editor_wait;
    std::vector<Grant> grants;
    std::deque<LostGrant> lost;
    std::mutex mailbox_lock;
    std::shared_ptr<Exchange> mailbox;
    AudioJobs audio;
    script::ScriptRuns scripts;
    DeviceReader reader;
    // Destroy the pipe before the mailbox and job service it can access.
    std::unique_ptr<platform::LocalPipe> pipe;

#ifdef KJ_ENABLE_LIVE_VERIFICATION
    std::chrono::minutes grant_clock_offset{};
#endif
    Clock::time_point grant_now() const;

    void synchronize();
    void remember_loss(const std::string& ticket, const char* reason);
    void record_outcome(std::deque<RequestOutcome>& outcomes, RequestOutcome outcome);
    // Decodes one approved file per call so clients can keep polling, then commits all of them as one revision.
    void advance_import();
    // Carries out a save or export that needs no confirmation.
    void advance_file();
    void drop_requests_for(const std::string& owner);
    // Refuses a render or export while one runs. The client that started that one learns its ID and progress.
    [[noreturn]] void refuse_export(const std::string& owner) const;
    void drop_requests();
    // A refused base also says what changed after it, so the client can keep what is still true (ADR-073).
    juce::var refusal(const Request& request, const Error& error);
    void wait_for_editors(const std::string& owner, const EditorConflict&);
    juce::var describe_editors(std::span<const EditorRecord>) const;
    void cancel_export();
    // The folder that belongs to the open project, or empty when it has none yet.
    std::filesystem::path own_folder() const { return state.path.empty() ? home : state.path.parent_path(); }
    void run_preset(PendingFile&, const std::filesystem::path&, bool replace);
    // Records the outcome of an export that the workspace finished.
    void advance_export();
    juce::var dispatch_files(const Request&, const Grant&);
    juce::var dispatch_script(const Request&, Grant&);
    Revision commit_script(const script::Run&, std::span<const Command>);
    std::string receive(std::string, std::uint32_t, const platform::LocalPipe::Cancelled&);
    juce::var dispatch(Request&);
    juce::var history_result(const Request&, unsigned scopes, const std::string& client);
    void keep_before(Grant&);
    juce::var dispatch_audio(Request&, Grant&);
    juce::var dispatch_bounce(Request&, Grant&);
};

} // namespace kj::ui
