#include <kj/script_project.hpp>
#include <kj/script_runs.hpp>

#include "script_listening.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <ostream>
#include <random>

namespace kj::script {
namespace {

std::string lua_name(std::string_view name) {
    std::string text(name);
    std::ranges::replace(text, '-', '_');
    return text;
}

ValueMap one_table(const List& arguments, const std::string& operation) {
    if (arguments.empty()) return {};
    if (arguments.size() == 1) {
        if (const auto* fields = std::get_if<Record>(&arguments.front().data)) return *fields;
        if (const auto* none = std::get_if<List>(&arguments.front().data); none && none->empty()) return {};
    }
    throw Error(ErrorCode::format, "Pass one table with named fields, such as { name = \"Drums\" }", {0, operation, {}, {}, {}});
}

// A whole number given by position.
std::int64_t position_argument(const List& arguments, std::size_t index, const char* name, std::optional<std::int64_t> initial = {}) {
    if (index >= arguments.size() || std::holds_alternative<std::monostate>(arguments[index].data)) {
        if (initial) return *initial;
        throw Error(ErrorCode::format, std::string("Missing ") + name);
    }
    if (const auto* whole = std::get_if<std::int64_t>(&arguments[index].data)) return *whole;
    if (const auto* number = std::get_if<double>(&arguments[index].data); number && std::abs(*number) < 9e15 && *number == std::trunc(*number))
        return static_cast<std::int64_t>(*number);
    throw Error(ErrorCode::format, std::string("Expected a whole number for ") + name);
}

void require_runtime(const SavedScript& script) {
    if (script.runtime != script_runtime)
        throw Error(ErrorCode::version, "The script \"" + script.name + "\" was written for " + script.runtime + ". This KJ runs " + std::string(script_runtime));
}

class Binding {
public:
    Binding(const Snapshot& base, const DeviceCatalog& devices, const MediaServices& media, Mode mode, const Hooks& hooks, Report& report)
        : candidate_(base, devices, media, {max_created, max_commands}), devices_(devices), mode_(mode), hooks_(hooks), report_(report), listener_(devices, hooks, report) {
        for (const auto& operation : operation_list())
            bind(lua_name(operation.name), [this, operation](const List& arguments) { return apply(operation, arguments); });
        for (const auto& query : project_queries())
            bind("query." + std::string(query.kind), [this, kind = std::string(query.kind)](const List& arguments) {
                return List{read_project(kind, candidate_.project(), devices_, one_table(arguments, kind), hooks_.admit)};
            });
        for (const auto& [kind, read] : hooks.queries)
            bind("query." + kind, [&kind, &read](const List& arguments) { return List{read(one_table(arguments, kind))}; });
        bind("tick", [this](const List& arguments) {
            const auto bar = position_argument(arguments, 0, "the bar"), beat = position_argument(arguments, 1, "the beat", 1);
            return List{{MeterIndex(candidate_.project().meters).tick(bar, beat, position_argument(arguments, 2, "the tick", 0)).value}};
        });
        bind("position", [this](const List& arguments) {
            auto timing = timing_position(candidate_.project(), {position_argument(arguments, 0, "the tick")}, 48'000);
            return List{*find_value(timing, "musicalPosition")};
        });
        bind("check", [this](const List&) {
            try {
                candidate_.check();
            } catch (const Error& error) {
                throw locate_error(error, candidate_.commands());
            }
            return List{};
        });
        bind("progress", [this](const List& arguments) {
            const auto* number = arguments.empty() ? nullptr : std::get_if<double>(&arguments[0].data);
            const auto* whole = arguments.empty() ? nullptr : std::get_if<std::int64_t>(&arguments[0].data);
            if (!number && !whole) throw Error(ErrorCode::format, "Progress is a number from 0 to 1 and a text");
            const auto fraction = number ? *number : static_cast<double>(*whole);
            const auto* text = arguments.size() > 1 ? std::get_if<std::string>(&arguments[1].data) : nullptr;
            const auto label = text ? *text : std::string{};
            if (!(fraction >= 0 && fraction <= 1) || label.size() > max_step_name_bytes || (!label.empty() && !valid_name(label)))
                throw Error(ErrorCode::format, "Progress is a number from 0 to 1 and at most 64 bytes of text");
            if (hooks_.progress) hooks_.progress(fraction, label);
            return List{};
        });
        bind("require", [this](const List& arguments) {
            const auto* name = arguments.size() == 1 ? std::get_if<std::string>(&arguments[0].data) : nullptr;
            if (!name) throw Error(ErrorCode::format, "require takes the name of a script in this project");
            const auto& script = find_script(candidate_.project(), *name);
            require_runtime(script);
            return List{{script.source}};
        });
        // Last, because their time counts apart.
        const auto listen = [this](const char* name, auto method) {
            bind(name, [this, name, method](const List& arguments) {
                return (listener_.*method)([this] { return heard(); }, one_table(arguments, name), stop_);
            });
            ++listening_;
        };
        listen("render", &Listener::render);
        listen("analyze", &Listener::analyze);
        listen("analyze_tracks", &Listener::analyze_tracks);
    }

    const std::vector<std::string>& names() const { return names_; }
    const Candidate& candidate() const { return candidate_; }

    // Keeps the program in the project, as a part of the same edit. A script with this name is replaced.
    ScriptId save(const std::string& name, const Request& request, std::int64_t seed) {
        const auto& base = *candidate_.base().project;
        const auto& now = candidate_.project();
        SavedScript::Results made{base.next_id, now.next_id, base.next_source_id, now.next_source_id};
        if (made.first == made.end) made.first = made.end = 0;
        if (made.first_source == made.end_source) made.first_source = made.end_source = 0;
        const auto arguments = std::holds_alternative<std::monostate>(request.args.data) ? std::string{} : json_text(request.args);
        const auto known = std::ranges::find(now.scripts, name, &SavedScript::name);
        ScriptId script;
        if (known == now.scripts.end()) {
            script = {candidate_.apply(AddScript{name, request.source, arguments, static_cast<std::uint64_t>(seed)}).entities.front()};
        } else {
            script = known->id;
            candidate_.apply(SetScriptSource{script, request.source});
            candidate_.apply(SetScriptArguments{script, arguments, static_cast<std::uint64_t>(seed)});
        }
        candidate_.apply(SetScriptResults{script, made});
        return script;
    }
    std::size_t listening() const { return listening_; } // So many functions at the end.

    Answer call(std::size_t function, const List& arguments, std::stop_token stop) {
        stop_ = std::move(stop);
        try {
            return functions_.at(function)(arguments);
        } catch (const Error&) {
            if (++errors_ > max_caught_errors)
                throw RunAborted{{.code = "limit", .message = "The script caused more than 1,000 errors"}};
            throw;
        }
    }

private:
    void bind(std::string name, std::function<List(const List&)> function) {
        names_.push_back(std::move(name));
        functions_.push_back(std::move(function));
    }

    std::shared_ptr<const Project> heard() const {
        try {
            return heard_project(candidate_.result().state.project, candidate_.commands());
        } catch (const Error& error) {
            throw locate_error(error, candidate_.commands());
        }
    }

    List apply(const OperationInfo& operation, const List& arguments) {
        const std::string name(operation.name);
        if (mode_ == Mode::read) throw Error(ErrorCode::invalid, "This run only reads the project", {0, name, {}, {}, {}});
        auto command = read_command(name, one_table(arguments, name));
        Candidate::Created created;
        try {
            if (hooks_.before) hooks_.before(command);
            created = candidate_.apply(std::move(command));
        } catch (const Error& error) {
            if (error.fault && !error.fault->operation.empty()) throw;
            auto where = error.fault.value_or(CommandFault{});
            where.operation = name;
            throw Error(error.code, error.what(), std::move(where));
        }
        ++report_.operations[name];
        report_.created_total += created.entities.size() + created.sources.size() + created.timing.size() + created.assets.size();
        const auto main = main_created(operation.creates, created);
        if (main && operation.creates != "note") report_.created[std::string(operation.creates)].push_back(main);
        const auto ids = [](const std::vector<std::uint64_t>& values) {
            List list;
            list.reserve(values.size());
            for (const auto id : values) list.push_back({id});
            return Value{std::move(list)};
        };
        Record receipt{{"created", ids(created.entities)}, {"createdSources", ids(created.sources)}, {"createdTiming", ids(created.timing)},
                       {"createdAssets", ids(created.assets)}};
        if (!created.missing_sounds.empty()) {
            List names;
            for (auto& sound : created.missing_sounds) names.push_back({std::move(sound)});
            receipt.emplace_back("missingSounds", Value{std::move(names)});
        }
        return {main ? Value{main} : Value{}, {std::move(receipt)}};
    }

    Candidate candidate_;
    const DeviceCatalog& devices_;
    Mode mode_;
    const Hooks& hooks_;
    Report& report_;
    std::vector<std::string> names_;
    std::vector<std::function<List(const List&)>> functions_;
    std::size_t errors_{}, listening_{};
    std::stop_token stop_; // Of the current call.
    Listener listener_;
};

std::int64_t new_seed() {
    std::random_device random;
    return static_cast<std::int64_t>(((std::uint64_t{random()} << 32) | random()) >> 11); // Exact in every JSON reader.
}

} // namespace

Report run_on_project(const std::filesystem::path& program, const Snapshot& base, const DeviceCatalog& devices, const MediaServices& media,
                      const Request& asked, const Hooks& hooks, std::stop_token stop) {
    Request request = asked;
    if (!request.saved.empty()) {
        if (!request.source.empty()) throw Error(ErrorCode::invalid, "Run a saved script or a new one, not both");
        const auto& script = find_script(*base.project, request.saved);
        require_runtime(script);
        request.source = script.source;
        if (std::holds_alternative<std::monostate>(request.args.data) && !script.arguments.empty()) request.args = read_json(script.arguments);
        if (!request.seed) request.seed = static_cast<std::int64_t>(script.seed);
    }
    if (!request.save.empty()) {
        if (request.mode != Mode::preview) throw Error(ErrorCode::invalid, "Only a preview or a commit can save its script");
        if (!valid_name(request.save)) throw Error(ErrorCode::invalid, "Invalid script name");
        if (request.seed && (*request.seed < 0 || std::cmp_greater(*request.seed, max_entity_id)))
            throw Error(ErrorCode::invalid, "A saved script needs a seed from 0 to " + std::to_string(max_entity_id));
    }
    Report report;
    report.seed = request.seed ? *request.seed : new_seed();
    report.edit = {base, {}};
    Binding binding(base, devices, media, request.mode, hooks, report);
    const Start start{.source = request.source, .args = request.args,
                      .constants = {{"ppq", {std::int64_t{ticks_per_quarter}}}, {"base", {base.revision}}},
                      .seed = report.seed, .check_only = request.mode == Mode::check, .limits = request.limits, .functions = binding.names(),
                      .listening = binding.listening()};
    report.outcome = run_script(program, start, [&](std::size_t function, const List& arguments, std::stop_token work) {
        return binding.call(function, arguments, std::move(work));
    }, std::move(stop));
    if (!report.outcome.failure) {
        try {
            if (!request.save.empty()) report.saved = binding.save(request.save, request, report.seed);
            report.edit = binding.candidate().result();
            report.commands = binding.candidate().commands();
        } catch (const Error& source) {
            const auto error = locate_error(source, binding.candidate().commands());
            const auto where = error.fault.value_or(CommandFault{});
            report.outcome.result = {};
            report.outcome.failure = Failure{.code = std::string(code_name(error.code)), .message = std::string("The project would not be valid: ") + error.what(),
                                             .operation = where.operation, .field = where.field};
        }
    }
    return report;
}

namespace {
Value whole(auto number) { return {static_cast<std::int64_t>(number)}; }

// What a report says beside its state and revisions.
Record report_fields(const Report& report, Revision base) {
    const auto& outcome = report.outcome;
    Record fields{{"changed", {report.edit.state.revision != base}},
                  {"seed", {static_cast<std::uint64_t>(report.seed)}},
                  {"result", outcome.result},
                  {"printed", {outcome.printed}},
                  {"printedCut", {outcome.printed_cut}}};
    if (report.seed < 0) std::ranges::find(fields, "seed", &Record::value_type::first)->second = {std::to_string(report.seed)};
    Record operations, created;
    std::size_t listed = 0;
    constexpr std::size_t most = 1'000; // A script returns the IDs that it cares about.
    bool complete = true;
    if (!outcome.failure) {
        for (const auto& [name, count] : report.operations) operations.emplace_back(name, whole(count));
        for (const auto& [kind, ids] : report.created) {
            List list;
            for (const auto id : ids) {
                if (listed == most) { complete = false; break; }
                list.push_back({id});
                ++listed;
            }
            created.emplace_back(kind, Value{std::move(list)});
        }
    }
    fields.emplace_back("operations", Value{std::move(operations)});
    fields.emplace_back("created", Value{std::move(created)});
    fields.emplace_back("createdComplete", Value{complete});
    fields.emplace_back("createdEntities", whole(outcome.failure ? 0 : report.created_total));
    fields.emplace_back("scriptMillis", whole(outcome.script_time.count()));
    fields.emplace_back("totalMillis", whole(outcome.total_time.count()));
    if (report.saved.value && !outcome.failure) fields.emplace_back("savedScript", Value{report.saved.value});
    if (report.renders) {
        fields.emplace_back("renders", whole(report.renders));
        fields.emplace_back("listenMillis", whole(outcome.listen_time.count()));
    }
    if (const auto& failure = outcome.failure) {
        Record error{{"code", {failure->code}}, {"message", {failure->message}}};
        for (const auto& [name, text] : {std::pair{"operation", &failure->operation}, {"field", &failure->field}, {"expected", &failure->expected}, {"received", &failure->received}})
            if (!text->empty()) error.emplace_back(name, Value{*text});
        if (failure->line) error.emplace_back("line", whole(failure->line));
        fields.emplace_back("error", Value{std::move(error)});
    }
    return fields;
}
} // namespace

void write_report(std::ostream& out, const Report& report, Revision base) {
    Record fields{{"state", {std::string(report.outcome.failure ? "failed" : "finished")}},
                  {"revision", {base}},
                  {"candidateRevision", {report.edit.state.revision}}};
    std::ranges::move(report_fields(report, base), std::back_inserter(fields));
    write_client_json(out, {std::move(fields)});
}

void write_run(std::ostream& out, const Run& run) {
    constexpr std::array states{"running", "finished", "committed", "failed", "cancelled"};
    const auto mode = run.publish ? "commit" : run.mode == Mode::check ? "check" : run.mode == Mode::read ? "read" : "preview";
    Record fields{{"runId", {run.id}},
                  {"state", {std::string(states[static_cast<std::size_t>(run.state)])}},
                  {"mode", {std::string(mode)}},
                  {"step", {run.step}},
                  {"baseRevision", {run.base.revision}},
                  {"elapsedMillis", whole(run.elapsed.count())}};
    if (run.state == Run::State::running) {
        fields.emplace_back("progress", Value{run.progress});
        fields.emplace_back("progressText", Value{run.progress_text});
    }
    if (run.report) {
        if (run.revision) fields.emplace_back("revision", Value{*run.revision});
        else if (run.state == Run::State::finished && run.mode == Mode::preview)
            fields.emplace_back("candidateRevision", Value{run.report->edit.state.revision});
        std::ranges::move(report_fields(*run.report, run.base.revision), std::back_inserter(fields));
    }
    write_client_json(out, {std::move(fields)});
}

bool isolation_available() noexcept {
#if defined(_WIN32) || (defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__)))
    return true;
#else
    return false;
#endif
}

} // namespace kj::script
