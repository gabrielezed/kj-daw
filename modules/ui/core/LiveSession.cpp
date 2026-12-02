#include "LiveSession.hpp"

#include <kj/api.hpp>
#include <kj/records.hpp>

#include <future>

namespace kj::ui {
namespace {
using juce::var;
using namespace std::chrono_literals;
constexpr unsigned protocol = 1;
constexpr int page_limit = 128;
constexpr std::size_t batch_limit = 64;
constexpr std::size_t creation_limit = 8192;

struct LiveError { const char* code; const char* message; const char* reason{}; };

var object(std::initializer_list<std::pair<const char*, var>> fields) {
    const juce::DynamicObject::Ptr output(new juce::DynamicObject());
    for (const auto& [key, value] : fields) output->setProperty(key, value);
    return var(output.get());
}

var number(std::uint64_t value) { return juce::String(std::to_string(value)); }
var tick_value(Tick value) { return static_cast<juce::int64>(value.value); }

bool opaque_id(std::string_view value) {
    return value.size() == 64 && value.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

bool same_ticket(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    unsigned difference{};
    for (std::size_t i = 0; i < left.size(); ++i)
        difference |= static_cast<unsigned>(left[i] ^ right[i]);
    return difference == 0;
}

var failure(std::uint64_t id, std::string_view code, const char* message, const char* reason = nullptr) {
    auto error = object({{"code", juce::String(std::string(code))}, {"message", message}});
    if (reason) error.getDynamicObject()->setProperty("reason", reason);
    return object({{"protocol", int(protocol)}, {"id", id ? number(id) : var{}}, {"ok", false},
        {"error", error}});
}

var success(std::uint64_t id, var result) {
    return object({{"protocol", int(protocol)}, {"id", number(id)}, {"ok", true}, {"result", result}});
}

var serialize_ids(std::span<const std::uint64_t> ids) {
    juce::Array<var> values;
    values.ensureStorageAllocated(static_cast<int>(ids.size()));
    for (const auto id : ids) values.add(number(id));
    return values;
}

template<class Items, class Convert>
var page(Revision revision, const Items& items, std::size_t offset, std::size_t limit, Convert convert) {
    if (offset > items.size() || limit == 0 || limit > page_limit)
        throw Error(ErrorCode::invalid, "Invalid page range");
    juce::Array<var> values;
    const auto count = std::min(limit, items.size() - offset);
    for (std::size_t i = offset; i < offset + count; ++i) values.add(convert(items[i]));
    return object({{"revision", number(revision)}, {"items", values},
        {"total", int(items.size())}, {"nextOffset", offset + count < items.size() ? var(int(offset + count)) : var{}}});
}

enum Method {
    hello, request_access, describe, discover, disconnect, tracks, clips, notes, selection, preview, commit, undo, redo
};
constexpr struct MethodInfo {
    const char* name;
    const char* permission;
    const char* parameters;
} methods[] = {
    {"session.hello", "public", ""},
    {"session.request", "public", "\"client label\""},
    {"session.describe", "project.read", ""},
    {"api.discover", "project.read", ""},
    {"session.disconnect", "project.read", ""},
    {"tracks.list", "project.read", "revision offset limit"},
    {"clips.list", "project.read", "revision trackId offset limit"},
    {"midi.notes.list", "project.read", "revision clipId offset limit"},
    {"ui.selection.get", "project.read", ""},
    {"transaction.preview", "project.write", "baseRevision + KJ-EDIT batch"},
    {"transaction.commit", "project.write", "baseRevision + KJ-EDIT batch"},
    {"history.undo", "project.write", "baseRevision"},
    {"history.redo", "project.write", "baseRevision"}
};

var discovery(bool write) {
    std::ostringstream stream;
    write_discovery(stream);
    auto schema = juce::JSON::parse(juce::String(stream.str()));
    schema["access"].getDynamicObject()->setProperty("liveSession", true);
    juce::Array<var> live_methods;
    for (const auto& method : methods)
        live_methods.add(object({{"name", method.name}, {"permission", method.permission},
                                 {"parameters", method.parameters},
                                 {"granted", write || std::string_view(method.permission) != "project.write"}}));
    schema.getDynamicObject()->setProperty("live",
        object({{"protocol", int(protocol)}, {"maxBatch", int(batch_limit)}, {"maxCreated", int(creation_limit)},
                {"pageLimit", page_limit},
                {"methods", live_methods}, {"notifications", "revision polling"}}));
    return schema;
}
} // namespace

struct LiveSession::Request {
    std::string raw, session, credential, label;
    std::uint64_t id{}, parent{};
    Revision base{};
    std::size_t offset{}, count{};
    std::uint32_t pid{};
    Method method{};
    std::vector<Command> commands;

    bool writing() const { return method >= preview; }
    bool replayable() const { return method >= commit; }

    void parse() {
        if (raw.find('\0') != std::string::npos) throw Error(ErrorCode::format, "Embedded NUL");
        std::istringstream input(raw);
        std::string line;
        if (!read_record(input, line)) throw Error(ErrorCode::format, "Missing request header");
        Record header(line);
        if (header.word() != "KJ-LIVE") throw Error(ErrorCode::format, "Unknown request signature");
        const auto version = header.integer<unsigned>();
        id = header.integer<std::uint64_t>();
        if (!id) throw Error(ErrorCode::format, "Request ID must be positive");
        if (version != protocol) throw Error(ErrorCode::version, "Unsupported live protocol version");
        const auto name = header.word();
        const auto found = std::ranges::find(methods, name, &MethodInfo::name);
        if (found == std::end(methods)) throw LiveError{"method", "Unknown live method"};
        method = static_cast<Method>(found - methods);
        session = header.word();
        credential = header.word();
        if ((method == hello ? session != "-" : !opaque_id(session)) ||
            (method <= request_access ? credential != "-" : credential != "-" && !opaque_id(credential)))
            throw Error(ErrorCode::format, "Invalid session or credential field");
        if (method == request_access) {
            label = header.name();
            if (!valid_name(label) || label.size() > 64) throw Error(ErrorCode::invalid, "Invalid client label");
        }
        if (method >= tracks && method <= notes) {
            base = header.integer<Revision>();
            if (method != tracks) parent = header.integer<std::uint64_t>();
            offset = header.integer<std::size_t>();
            count = header.integer<std::size_t>();
        }
        if (writing()) base = header.integer<Revision>();
        header.end();
        if (method == preview || method == commit) {
            commands = read_batch(input);
            if (commands.empty() || commands.size() > batch_limit)
                throw Error(ErrorCode::limit, "Live batches require between 1 and 64 commands");
        } else if (input.peek() != std::char_traits<char>::eof()) {
            throw Error(ErrorCode::format, "Unexpected request body");
        }
    }
};

struct LiveSession::Exchange {
    Request request;
    std::promise<var> result;
};

void LiveSession::start() {
    if (pipe) return;
    session_id = platform::LocalPipe::random_id();
    generation = state.generation;
    pipe = std::make_unique<platform::LocalPipe>([this](auto bytes, auto pid, const auto& cancelled) {
        return receive(std::move(bytes), pid, cancelled);
    });
}

void LiveSession::stop() {
    pipe.reset();
    grants.clear();
    pairing.reset();
    lost.clear();
}

void LiveSession::remember_loss(const std::string& ticket, const char* reason) {
    lost.push_back({ticket, reason});
    if (lost.size() > 16) lost.pop_front();
}

void LiveSession::revoke() {
    for (const auto& grant : grants) remember_loss(grant.client.ticket, "revoked");
    if (pairing) remember_loss(pairing->ticket, "revoked");
    grants.clear();
    pairing.reset();
}

void LiveSession::synchronize() {
    if (generation != state.generation) {
        grants.clear();
        pairing.reset();
        lost.clear();
        session_id = platform::LocalPipe::random_id();
        generation = state.generation;
    }
    const auto now = grant_now();
    if (pairing && now >= pairing_deadline) {
        remember_loss(pairing->ticket, "expired");
        pairing.reset();
    }
    std::erase_if(grants, [this, now](const Grant& grant) {
        if (grant.expires > now) return false;
        remember_loss(grant.client.ticket, "expired");
        return true;
    });
}

std::optional<LiveSession::Pairing> LiveSession::pending() const {
    if (state.generation != generation || grant_now() >= pairing_deadline) return {};
    return pairing;
}

LiveSession::Clock::time_point LiveSession::grant_now() const {
#ifdef KJ_ENABLE_LIVE_VERIFICATION
    return Clock::now() + grant_clock_offset;
#else
    return Clock::now();
#endif
}

void LiveSession::decide(const std::string& ticket, bool allow, bool write) {
    synchronize();
    if (!pairing || pairing->ticket != ticket) throw Error(ErrorCode::missing, "The connection request expired");
    auto client = std::move(*pairing);
    pairing.reset();
    if (allow) grants.push_back({std::move(client), grant_now() + 30min, write, 0, {}, {}});
    else remember_loss(client.ticket, "denied");
}

juce::String LiveSession::status() const {
    if (!pipe) return {};
    if (pending()) return "Local access: connection request awaiting review";
    if (grants.empty()) return "Local access: waiting for a client";
    return "Local access: " + juce::String(grants.size()) +
        (grants.size() == 1 ? " authorized client" : " authorized clients");
}

juce::StringArray LiveSession::connections() const {
    juce::StringArray clients;
    for (const auto& grant : grants)
        clients.add(juce::String(grant.client.label) + (grant.write ? " (read and edit)" : " (read only)"));
    return clients;
}

std::string LiveSession::receive(std::string bytes, std::uint32_t pid, const platform::LocalPipe::Cancelled& cancelled) {
    auto job = std::make_shared<Exchange>();
    auto& request = job->request;
    request.raw = std::move(bytes);
    request.pid = pid;
    var reply;
    try {
        request.parse();
        if (cancelled()) return {};
        auto future = job->result.get_future();
        {
            std::scoped_lock lock(mailbox_lock);
            mailbox = job;
        }
        const auto deadline = Clock::now() + 5s;
        while (future.wait_for(20ms) != std::future_status::ready) {
            const auto gone = cancelled();
            if (gone || Clock::now() >= deadline) {
                std::scoped_lock lock(mailbox_lock);
                if (mailbox == job) mailbox.reset();
                if (gone) return {};
                throw LiveError{"timeout", "Response deadline exceeded"};
            }
        }
        reply = future.get();
    } catch (const Error& error) {
        reply = failure(request.id, code_name(error.code), error.what());
    } catch (const LiveError& error) {
        reply = failure(request.id, error.code, error.message, error.reason);
    } catch (const std::exception&) {
        reply = failure(request.id, "internal", "Could not process the live request");
    }
    return juce::JSON::toString(reply, true).toStdString();
}

void LiveSession::tick() {
    if (!pipe) return;
    std::shared_ptr<Exchange> job;
    {
        std::scoped_lock lock(mailbox_lock);
        job.swap(mailbox);
    }
    try {
        synchronize();
        if (job) job->result.set_value(dispatch(job->request));
    } catch (const Error& error) {
        if (job) job->result.set_value(failure(job->request.id, code_name(error.code), error.what()));
    } catch (const LiveError& error) {
        if (job) job->result.set_value(failure(job->request.id, error.code, error.message, error.reason));
    } catch (const std::exception&) {
        if (job) job->result.set_value(failure(job->request.id, "internal", "Could not execute the live request"));
    }
}

juce::var LiveSession::dispatch(const Request& r) {
    const auto reply = [&r](var result) { return success(r.id, std::move(result)); };
    if (r.method == hello) {
        return reply(object({{"protocol", int(protocol)}, {"apiVersion", int(api_version)},
            {"session", juce::String(session_id)}, {"endpoint", juce::String(platform::LocalPipe::endpoint())}}));
    }
    if (r.session != session_id) throw LiveError{"session", "The requested session is no longer open"};
    if (r.method == request_access) {
        if (pairing || grants.size() >= 4) throw LiveError{"busy", "No pairing slot is available"};
        pairing = Pairing{platform::LocalPipe::random_id(), r.label, r.pid};
        pairing_deadline = grant_now() + 60s;
        return reply(object({{"ticket", juce::String(pairing->ticket)}, {"approvalSeconds", 60}}));
    }
    if (pairing && same_ticket(r.credential, pairing->ticket))
        throw LiveError{"pending", "Awaiting musician approval"};
    const auto found = std::ranges::find_if(grants, [&](const Grant& grant) {
        return same_ticket(grant.client.ticket, r.credential);
    });
    if (found == grants.end()) {
        const auto previous = std::ranges::find_if(lost, [&](const LostGrant& grant) {
            return same_ticket(grant.ticket, r.credential);
        });
        throw LiveError{"unauthorized", "A valid grant is required", previous == lost.end() ? nullptr : previous->reason};
    }
    auto& grant = *found;
    if (r.writing() && !grant.write) throw LiveError{"permission", "This grant permits project reads only"};
    if (r.method == disconnect) {
        grants.erase(found);
        return reply(object({{"disconnected", true}}));
    }
    const auto& snapshot = state.view;
    const auto& project = *snapshot.project;
    if (r.method == describe) {
        juce::Array<var> permissions{var("project.read")};
        if (grant.write) permissions.add(var("project.write"));
        return reply(object({{"session", juce::String(session_id)}, {"apiVersion", int(api_version)},
            {"projectName", juce::String(project.name)}, {"revision", number(snapshot.revision)},
            {"milliBpm", int(project.milli_bpm)}, {"trackCount", int(project.tracks.size())}, {"dirty", state.dirty()},
            {"canUndo", state.history_available(false)}, {"canRedo", state.history_available(true)},
            {"permissions", permissions}}));
    }
    if (r.method == discover) return reply(discovery(grant.write));
    if (r.method == selection) {
        juce::Array<var> notes_selected, clips_selected;
        for (const auto id : state.selection.notes) {
            if (notes_selected.size() == page_limit) break;
            notes_selected.add(number(id.value));
        }
        for (const auto id : state.selection.clips) {
            if (clips_selected.size() == page_limit) break;
            clips_selected.add(number(id.value));
        }
        return reply(object({{"revision", number(snapshot.revision)}, {"trackId", number(state.selection.track.value)},
            {"clipId", number(state.selection.clip.value)}, {"clipIds", clips_selected}, {"noteIds", notes_selected},
            {"truncated", state.selection.notes.size() > page_limit || state.selection.clips.size() > page_limit}}));
    }
    if (r.method >= tracks && r.method <= notes && r.base != snapshot.revision)
        throw Error(ErrorCode::conflict, "The observed revision changed");
    if (r.method == tracks) {
        return reply(page(snapshot.revision, project.tracks, r.offset, r.count, [](const Track& track) {
            return object({{"id", number(track.id.value)}, {"name", juce::String(track.name)}});
        }));
    }
    if (r.method == clips) {
        const auto track = std::ranges::find(project.tracks, TrackId{r.parent}, &Track::id);
        if (track == project.tracks.end()) throw Error(ErrorCode::missing, "Track does not exist");
        return reply(page(snapshot.revision, track->clips, r.offset, r.count, [](const MidiClip& clip) {
            return object({{"id", number(clip.id.value)}, {"name", juce::String(clip.name)},
                           {"start", tick_value(clip.start)}, {"length", tick_value(clip.length)}});
        }));
    }
    if (r.method == notes) {
        const auto clip = locate(project, ClipId{r.parent}).clip;
        if (!clip) throw Error(ErrorCode::missing, "Clip does not exist");
        return reply(page(snapshot.revision, clip->notes, r.offset, r.count, [](const Note& note) {
            return object({{"id", number(note.id.value)}, {"start", tick_value(note.data.start)},
                {"duration", tick_value(note.data.duration)}, {"pitch", int(note.data.pitch)}, {"velocity", int(note.data.velocity)}});
        }));
    }
    if (r.method == preview) {
        const auto candidate = state.preview(r.commands, r.base, creation_limit);
        return reply(object({{"revision", number(snapshot.revision)}, {"candidateRevision", number(candidate.state.revision)},
            {"changed", candidate.state.revision != snapshot.revision}, {"created", serialize_ids(candidate.created)}}));
    }
    if (r.replayable()) {
        if (r.id == grant.last_write && r.raw == grant.last_request && !grant.last_response.isVoid())
            return grant.last_response;
        if (r.id <= grant.last_write) throw LiveError{"duplicate_request", "Write request ID was already used"};
        grant.last_request = r.raw;
        grant.last_response = var{};
        grant.last_write = r.id;
        const auto previous = snapshot.revision;
        try {
            std::vector<std::uint64_t> created;
            if (r.method == commit) created = state.commit(r.commands, r.base, creation_limit);
            else state.history(r.method == redo, r.base);
            grant.last_response = reply(object({{"revision", number(snapshot.revision)},
                {"changed", previous != snapshot.revision}, {"created", serialize_ids(created)}}));
        } catch (const Error& error) {
            grant.last_response = failure(r.id, code_name(error.code), error.what());
        }
        return grant.last_response;
    }
    throw LiveError{"method", "Unknown live method"};
}

} // namespace kj::ui
