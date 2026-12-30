#include <kj/foundation.hpp>
#include <kj/script_run.hpp>

#include <catch2/catch_test_macros.hpp>

#include <thread>

using namespace kj;
using namespace kj::script;
using namespace std::chrono_literals;

namespace {
constexpr std::int64_t short_limit_ms = 500;

Start program(std::string source) {
    Start start;
    start.source = std::move(source);
    start.functions = {"echo", "tracks.add", "query.notes", "slow"};
    return start;
}

Answer respond(std::size_t function, const List& arguments, std::stop_token) {
    if (function == 1) throw Error(ErrorCode::invalid, "The name is missing", {0, "tracks.add", "name", "nothing", "text"});
    if (function == 3) std::this_thread::sleep_for(700ms);
    return arguments;
}

Outcome run(const Start& start, std::stop_token stop = {}) { return run_script(KJ_SCRIPT_PROGRAM, start, respond, stop); }
Outcome run(std::string source) { return run(program(std::move(source))); }

std::string result(std::string source) {
    const auto outcome = run(std::move(source));
    if (outcome.failure) FAIL(outcome.failure->code + ": " + outcome.failure->message);
    return json_text(outcome.result);
}

Failure failure(std::string source) {
    const auto outcome = run(std::move(source));
    REQUIRE(outcome.failure);
    return *outcome.failure;
}
} // namespace

TEST_CASE("A script computes, prints and returns a value", "[scripting]") {
    auto start = program(R"(
        print("bars", kj.args.bars, 1.5, nil)
        local notes = {}
        for step = 1, kj.args.bars do notes[#notes + 1] = { step * 960 // 2, "C" .. step } end
        return { notes = notes, half = 1 / 2, ok = true, none = {} }
    )");
    start.args = {Record{{"bars", {std::int64_t{2}}}}};
    const auto outcome = run(start);
    REQUIRE_FALSE(outcome.failure);
    CHECK(outcome.printed == "bars\t2\t1.5\tnil\n");
    CHECK_FALSE(outcome.printed_cut);
    CHECK(json_text(outcome.result) == R"({"half":0.5,"none":[],"notes":[[480,"C1"],[960,"C2"]],"ok":true})");
}

TEST_CASE("A script calls KJ and can catch its errors", "[scripting]") {
    CHECK(result("return { kj.echo(1, { name = 'x', list = { 1, 2 } }, false) }") == R"([1,{"list":[1,2],"name":"x"},false])");
    CHECK(result(R"(
        local ok, problem = pcall(kj.tracks.add, {})
        return { ok, problem.code, problem.field, tostring(problem) }
    )") == R"json([false,"invalid","name","tracks.add: The name is missing (name: expected text, received nothing), line 2"])json");

    const auto uncaught = failure("\n\nkj.tracks.add{}");
    CHECK(uncaught.code == "invalid");
    CHECK(uncaught.operation == "tracks.add");
    CHECK(uncaught.message == "The name is missing");
    CHECK(uncaught.line == 3);

    CHECK(failure("kj.echo(print)").message == "argument 1 is a function, which cannot leave the script");
    CHECK(failure("kj.echo{ a = { 1, 2, x = 3 } }").message ==
          "argument 1.a must be a plain list without gaps, or a table with only text keys");
}

TEST_CASE("An error text of a script is limited and readable", "[scripting]") {
    const auto forged = failure(R"(
        local ok, problem = pcall(kj.tracks.add, {})
        problem.code = "conflict" problem.message = string.rep("\xc3\xa8", 1000000) problem.field = "\xff"
        error(problem)
    )");
    CHECK(forged.code == "script_error"); // KJ never answered `conflict`.
    CHECK(forged.message.size() == 4096);
    CHECK(valid_utf8(forged.message));
    CHECK(forged.field == "\xef\xbf\xbd");
    const auto cut = failure("error('a' .. string.rep('\\xc3\\xa8', 4000), 0)");
    CHECK(valid_utf8(cut.message));
    CHECK(cut.message.size() > 4000);

    const auto printed = run(program("print('\\xff\\xc3') print('fine \\xc3\\xa8')"));
    CHECK(printed.printed == "\xef\xbf\xbd\xef\xbf\xbd\nfine \xc3\xa8\n");
}

TEST_CASE("Script errors name their code and line", "[scripting]") {
    const auto syntax = failure("local a = 1\nlocal = 2");
    CHECK(syntax.code == "script_syntax");
    CHECK(syntax.line == 2);
    const auto loop = failure("for i = 1, 3 do\n  i = i + 1\nend");
    CHECK(loop.code == "script_syntax");
    CHECK(loop.message.find("const") != std::string::npos);
    const auto runtime = failure("local t\n\nreturn t.x");
    CHECK(runtime.code == "script_error");
    CHECK(runtime.line == 3);
    CHECK(runtime.message.starts_with("attempt to index a nil value"));
    CHECK(failure("error{}").message == "table: 1");
    CHECK(failure("local t = {} t.t = t return t").code == "script_result");
    CHECK(failure("return 0 / 0").code == "script_result");
    CHECK(failure("return ('x'):rep(70000)").code == "script_result");
    CHECK(failure("local t = {} for i = 1, 40 do t = { t, t } end return t").code == "script_result");

    auto check = program("while true do end");
    check.check_only = true;
    CHECK_FALSE(run(check).failure);
    CHECK_THROWS_AS(run(std::string(max_source_bytes + 1, ' ')), Error);
    CHECK_THROWS_AS(run("return '\xff'"), Error);
}

TEST_CASE("A script reaches only the allowed libraries", "[scripting]") {
    CHECK(result(R"(
        local names = {}
        for name in pairs(_G) do names[#names + 1] = name end
        table.sort(names)
        return table.concat(names, " ")
    )") == R"("_G _VERSION assert coroutine error getmetatable ipairs kj math next pairs pcall print rawequal rawget rawlen rawset select setmetatable string table tonumber tostring type utf8 xpcall")");
    CHECK(result("return { string.dump == nil, ('').dump == nil }") == "[true,true]");
    CHECK(failure("string.format('%p', {})").message == "string.format does not offer '%p'");
    CHECK(failure("string.format('%d', 'x')").message.starts_with("bad argument #2 to 'format'"));
    CHECK(failure("math.randomseed()").code == "script_error");
    CHECK(failure("\x1bLua").code == "script_syntax");
    CHECK(result("local a, b = {}, print return { tostring(a), tostring(b), ('%s %5.1f%% %s'):format(b, 2.5, a), tostring(a) }") ==
          R"(["table: 1","function: 2","function: 2   2.5% table: 1","table: 1"])");
}

TEST_CASE("Script arguments are read-only and keep their use as tables", "[scripting]") {
    auto start = program(R"(
        local ok = pcall(function() kj.args.list[1] = 9 end)
        local sum, keys = 0, {}
        for _, value in ipairs(kj.args.list) do sum = sum + value end
        for key in pairs(kj.args) do keys[#keys + 1] = key end
        table.sort(keys)
        return { ok, sum, #kj.args.list, keys, kj.args }
    )");
    start.args = {Record{{"list", {List{{std::int64_t{3}}, {std::int64_t{4}}}}}, {"name", {std::string("x")}}}};
    const auto outcome = run(start);
    REQUIRE_FALSE(outcome.failure);
    CHECK(json_text(outcome.result) == R"([false,7,2,["list","name"],{"list":[3,4],"name":"x"}])");
}

TEST_CASE("Hostile scripts end in time", "[scripting]") {
    struct Case {
        const char* name;
        const char* source;
        const char* code;
    };
    for (const auto& [name, source, code] : std::initializer_list<Case>{
             {"loop", "while true do end", "script_time"},
             {"protected loop", "while true do pcall(function() while true do end end) end", "script_time"},
             {"protected calls", "local function f() error('x') end while true do pcall(f) end", "script_time"},
             {"error handler", "while true do xpcall(error, function() while true do end end) end", "script_time"},
             {"coroutines", "while true do coroutine.wrap(function() pcall(function() while true do end end) end)() end", "script_time"},
             {"backtracking", "return (('a'):rep(60)):find(('a?'):rep(60) .. ('a'):rep(60) .. 'b')", "script_time"},
             {"finalizer", "setmetatable({}, { __gc = function() while true do end end }) while true do local t = {} end", "script_time"},
             {"allocation", "local t = {} while true do t[#t + 1] = ('x'):rep(1000000) .. #t end", "script_memory"},
             {"protected allocation", "local t = {} while true do pcall(function() while true do t[#t + 1] = ('x'):rep(1000000) .. #t end end) end", "script_time"},
             {"large text", "return ('x'):rep(1 << 40)", "script_memory"},
             {"recursion", "local function f() return 1 + f() end return f()", "script_error"},
             {"text recursion", "local t = setmetatable({}, { __index = function(t, k) return t[k .. 'x'] end }) return t.x", "script_error"},
             {"sort", "local t = {} for i = 1, 1000 do t[i] = i % 7 end table.sort(t, function() return true end)", "script_error"}}) {
        INFO(name);
        auto start = program(source);
        // A script that ends at another limit gets there first also in a debug build on a busy computer.
        const auto limit_ms = std::string_view(code) == "script_time" ? short_limit_ms : 10 * short_limit_ms;
        start.limits.script_ms = limit_ms;
        // Quick to fill, also with sanitizers. The recursion cases need more to reach their own limit.
        if (std::string_view(name).ends_with("allocation")) start.limits.memory_bytes = 32 * 1024 * 1024;
        const auto outcome = run(start);
        REQUIRE(outcome.failure);
        INFO(outcome.failure->message);
        CHECK(outcome.failure->code == code);
        CHECK(outcome.total_time < std::chrono::milliseconds(limit_ms) + 500ms);
    }
}

TEST_CASE("Waiting for KJ does not count as script time", "[scripting]") {
    auto start = program("kj.slow() return 1");
    start.limits.script_ms = 400;
    const auto outcome = run(start);
    CHECK_FALSE(outcome.failure);
    CHECK(outcome.script_time < 400ms);
    CHECK(outcome.total_time >= 700ms);

    start = program("while true do kj.slow() end");
    start.limits.total_ms = 1000;
    const auto stopped = run(start);
    REQUIRE(stopped.failure);
    CHECK(stopped.failure->code == "script_time");
}

TEST_CASE("A stop request ends a running script", "[scripting]") {
    std::stop_source stop;
    std::jthread later([&] {
        std::this_thread::sleep_for(200ms);
        stop.request_stop();
    });
    const auto began = std::chrono::steady_clock::now();
    const auto outcome = run(program("while true do end"), stop.get_token());
    REQUIRE(outcome.failure);
    CHECK(outcome.failure->code == "script_cancelled");
    CHECK(std::chrono::steady_clock::now() - began < 1500ms);
}

TEST_CASE("Printed text is cut at its limit between characters", "[scripting]") {
    auto start = program("for i = 1, 10 do print('città') end error('end')");
    start.limits.printed_bytes = 12;
    const auto outcome = run(start);
    REQUIRE(outcome.failure);
    CHECK(outcome.printed_cut);
    CHECK(outcome.printed == "città\ncitt");
}

TEST_CASE("The same script gives the same answer in every process", "[scripting]") {
    auto start = program(R"(
        local names, order = {}, {}
        for i = 1, 200 do names["name" .. i * 7919] = i end
        for name in pairs(names) do order[#order + 1] = name end
        local rolls = {}
        for i = 1, 20 do rolls[i] = math.random(1, 1 << 40) end
        kj.echo(order, tostring({}))
        return { order, rolls, math.random(), kj.seed }
    )");
    start.seed = 42;
    const auto first = run(start);
    REQUIRE_FALSE(first.failure);
    for (int round = 0; round < 4; ++round) CHECK(run(start).result == first.result);
    start.seed = 43;
    CHECK(run(start).result != first.result);
}

TEST_CASE("A missing script program is reported", "[scripting]") {
    CHECK_THROWS_AS(run_script("no-such-program", program("return 1"), respond), Error);
}
