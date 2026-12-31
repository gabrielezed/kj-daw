#include "runtime.hpp"

#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <new>
#include <vector>

// Lua is compiled as C++ here, so its errors are exceptions and unwind the C++ objects of these functions.
namespace kj::script {
namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr int hook_interval = 10'000;
constexpr std::string_view chunk_name = "=script";
constexpr std::string_view chunk_prefix = "script:";

// Keys of private registry and metatable entries. Scripts cannot create light userdata, so they cannot reach them.
constexpr char label_key{}, failure_key{}, target_key{}, module_key{};

struct Host {
    const Exchange& exchange;
    std::size_t memory_limit{}, memory_used{};
    Clock::time_point started{Clock::now()};
    Clock::duration waited{}, listened{}, script_limit{}, total_limit{};
    lua_Integer listening_from{}; // Functions from this index on render or measure audio.
    bool expired{};
    int line{};
    std::int64_t labels{};
    std::string printed{};
    std::size_t printed_limit{};
    bool printed_cut{};
};

// Lua would turn a foreign exception into an error that a script can catch. A broken connection or a lack of memory
// outside Lua ends the process instead, and KJ reports it.
template<lua_CFunction function>
int guarded(lua_State* L) {
    try {
        return function(L);
    } catch (const std::exception&) {
        std::_Exit(3);
    }
}

Host& host(lua_State* L) {
    void* data{};
    lua_getallocf(L, &data);
    return *static_cast<Host*>(data);
}

void* allocate(void* data, void* block, std::size_t old_size, std::size_t new_size) {
    auto& host = *static_cast<Host*>(data);
    if (!block) old_size = 0; // Lua passes the object type here.
    if (!new_size) {
        std::free(block);
        host.memory_used -= old_size;
        return nullptr;
    }
    if (new_size > old_size && new_size - old_size > host.memory_limit - host.memory_used) return nullptr;
    void* const result = std::realloc(block, new_size);
    if (!result) return new_size <= old_size ? block : nullptr; // Shrinking must never fail.
    host.memory_used += new_size;
    host.memory_used -= old_size;
    return result;
}

// The line of the innermost function of the program itself on the stack, or 0. `module` gets the place in a module that
// the program called, such as "Chords:12".
int current_line(lua_State* L, std::string* module = nullptr) {
    lua_Debug frame{};
    for (int level = 0; lua_getstack(L, level, &frame); ++level) {
        if (!lua_getinfo(L, "Sl", &frame) || frame.currentline <= 0) continue;
        if (std::string_view(frame.source, frame.srclen) == chunk_name) return frame.currentline;
        if (module && module->empty()) *module = std::string(frame.short_src) + ':' + std::to_string(frame.currentline);
    }
    return 0;
}

void check_time(lua_State* L, lua_Debug*) {
    auto& state = host(L);
    if (!state.expired) {
        const auto elapsed = Clock::now() - state.started;
        if (elapsed - state.waited < state.script_limit && elapsed - state.listened < state.total_limit) return;
        state.expired = true;
        state.line = current_line(L);
    }
    // From now on every instruction fails. At the normal interval a loop around pcall would swallow the error forever.
    lua_sethook(L, check_time, LUA_MASKCOUNT, 1);
    luaL_error(L, "the script ran out of time");
}

int remember_line(lua_State* L) {
    auto& state = host(L);
    if (!state.line) state.line = current_line(L);
    lua_settop(L, 1);
    return 1;
}

// Tables, functions and coroutines

bool has_address(int type) {
    return type == LUA_TTABLE || type == LUA_TFUNCTION || type == LUA_TTHREAD || type == LUA_TUSERDATA || type == LUA_TLIGHTUSERDATA;
}

// Pushes the text of a value. Memory addresses differ between runs, so objects are numbered in order of first use.
void push_text(lua_State* L, int index) {
    index = lua_absindex(L, index);
    if (!has_address(lua_type(L, index))) {
        luaL_tolstring(L, index, nullptr);
        return;
    }
    if (luaL_getmetafield(L, index, "__tostring") != LUA_TNIL) {
        lua_pop(L, 1);
        luaL_tolstring(L, index, nullptr);
        return;
    }
    const char* kind = luaL_typename(L, index);
    if (const int type = luaL_getmetafield(L, index, "__name"); type == LUA_TSTRING) kind = lua_tostring(L, -1);
    else if (type == LUA_TNIL) lua_pushnil(L);
    lua_rawgetp(L, LUA_REGISTRYINDEX, &label_key);
    lua_pushvalue(L, index);
    if (lua_rawget(L, -2) == LUA_TNIL) {
        lua_pop(L, 1);
        lua_pushvalue(L, index);
        lua_pushinteger(L, ++host(L).labels);
        lua_rawset(L, -3);
        lua_pushvalue(L, index);
        lua_rawget(L, -2);
    }
    lua_pushfstring(L, "%s: %I", kind, lua_tointeger(L, -1));
    lua_replace(L, -4);
    lua_pop(L, 2);
}

int script_tostring(lua_State* L) {
    luaL_checkany(L, 1);
    push_text(L, 1);
    return 1;
}

int script_print(lua_State* L) {
    auto& state = host(L);
    const int count = lua_gettop(L);
    const auto add = [&](std::string_view text) {
        if (state.printed_cut) return;
        auto room = state.printed_limit - state.printed.size();
        if (text.size() > room) {
            state.printed_cut = true;
            while (room && (static_cast<unsigned char>(text[room]) & 0xc0) == 0x80) --room; // Keep whole characters.
            text = text.substr(0, room);
        }
        state.printed += text;
    };
    for (int index = 1; index <= count; ++index) {
        if (index > 1) add("\t");
        push_text(L, index);
        std::size_t size{};
        const char* text = lua_tolstring(L, -1, &size);
        add({text, size});
        lua_pop(L, 1);
    }
    add("\n");
    return 0;
}

lua_CFunction original_format{}, original_seed{};

// string.format would print addresses for %p and for objects under %s.
int script_format(lua_State* L) {
    std::size_t size{};
    const char* data = luaL_checklstring(L, 1, &size);
    const std::string_view format(data, size);
    int argument = 1;
    for (std::size_t offset = 0; offset < format.size(); ++offset) {
        if (format[offset] != '%') continue;
        offset = format.find_first_not_of("-+ #0123456789.", offset + 1);
        if (offset == std::string_view::npos) break;
        if (format[offset] == '%') continue;
        ++argument;
        if (format[offset] == 'p') return luaL_error(L, "string.format does not offer '%%p'");
        if (format[offset] == 's' && has_address(lua_type(L, argument))) {
            push_text(L, argument);
            lua_replace(L, argument);
        }
    }
    return original_format(L);
}

int script_randomseed(lua_State* L) {
    luaL_argcheck(L, !lua_isnone(L, 1), 1, "a seed is needed, because a random one could not be repeated");
    return original_seed(L); // Shares the upvalue that holds the generator.
}

// kj.random(seed): a generator of its own with the interface of math.random.
int script_random(lua_State* L) {
    luaL_checknumber(L, 1);
    lua_pushcfunction(L, luaopen_math); // Every new library table has its own generator.
    lua_call(L, 0, 1);
    lua_getfield(L, -1, "randomseed");
    lua_pushvalue(L, 1);
    lua_call(L, 1, 0);
    lua_getfield(L, -1, "random");
    return 1;
}

// Values between Lua and KJ

int read_only_error(lua_State* L) { return luaL_error(L, "this table is read-only"); }

int target_length(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(lua_rawlen(L, lua_upvalueindex(1))));
    return 1;
}

int target_pairs(lua_State* L) {
    lua_getglobal(L, "next");
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushnil(L);
    return 3;
}

// Replaces the table on top of the stack with a view that rejects assignments.
void protect_table(lua_State* L) {
    lua_newtable(L);
    lua_createtable(L, 0, 6);
    lua_pushvalue(L, -3);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, read_only_error);
    lua_setfield(L, -2, "__newindex");
    lua_pushvalue(L, -3);
    lua_pushcclosure(L, target_length, 1);
    lua_setfield(L, -2, "__len");
    lua_pushvalue(L, -3);
    lua_pushcclosure(L, target_pairs, 1);
    lua_setfield(L, -2, "__pairs");
    lua_pushboolean(L, false);
    lua_setfield(L, -2, "__metatable");
    lua_pushvalue(L, -3);
    lua_rawsetp(L, -2, &target_key);
    lua_setmetatable(L, -2);
    lua_replace(L, -2);
}

void push_value(lua_State* L, Reader& from, bool read_only = false) {
    luaL_checkstack(L, 8, "values are nested too deeply");
    switch (from.peek()) {
        case Tag::nil: from.nil(), lua_pushnil(L); return;
        case Tag::no:
        case Tag::yes: lua_pushboolean(L, from.boolean()); return;
        case Tag::integer: lua_pushinteger(L, from.integer()); return;
        case Tag::number: lua_pushnumber(L, from.number()); return;
        case Tag::text: {
            const auto text = from.text();
            lua_pushlstring(L, text.data(), text.size());
            return;
        }
        case Tag::list: {
            const auto items = from.list();
            lua_createtable(L, static_cast<int>(items), 0);
            for (std::size_t index = 1; index <= items; ++index) {
                push_value(L, from, read_only);
                lua_rawseti(L, -2, static_cast<lua_Integer>(index));
            }
            break;
        }
        case Tag::record: {
            const auto fields = from.record();
            lua_createtable(L, 0, static_cast<int>(fields));
            for (std::size_t index = 0; index < fields; ++index) {
                const auto name = from.text();
                lua_pushlstring(L, name.data(), name.size());
                push_value(L, from, read_only);
                lua_rawset(L, -3);
            }
            break;
        }
    }
    if (read_only) protect_table(L);
}

[[noreturn]] void reject_value(lua_State* L, const std::string& path, const char* reason) {
    lua_pushlstring(L, path.data(), path.size());
    luaL_error(L, "%s %s", lua_tostring(L, -1), reason);
    std::abort(); // luaL_error does not return.
}

// Reads tables without metamethods, so a script cannot run code in the middle of a frame.
void write_value(lua_State* L, Writer& to, int index, std::string& path, std::size_t max_bytes, std::size_t depth = 0) {
    luaL_checkstack(L, 8, "values are nested too deeply");
    index = lua_absindex(L, index);
    if (depth > max_value_depth) reject_value(L, path, "is nested too deeply, or contains itself");
    if (to.size() > max_bytes) reject_value(L, path, "is too large");
    switch (lua_type(L, index)) {
        case LUA_TNIL: to.nil(); return;
        case LUA_TBOOLEAN: to.boolean(lua_toboolean(L, index)); return;
        case LUA_TNUMBER:
            if (lua_isinteger(L, index)) to.integer(lua_tointeger(L, index));
            else to.number(lua_tonumber(L, index));
            return;
        case LUA_TSTRING: {
            std::size_t size{};
            const char* text = lua_tolstring(L, index, &size);
            if (size > max_bytes) reject_value(L, path, "is too large");
            to.text({text, size});
            return;
        }
        case LUA_TTABLE: break;
        default: {
            const std::string reason = std::string("is a ") + luaL_typename(L, index) + ", which cannot leave the script";
            reject_value(L, path, reason.c_str());
        }
    }
    if (lua_getmetatable(L, index)) { // A read-only view stands for its target.
        if (lua_rawgetp(L, -1, &target_key) != LUA_TNIL) {
            write_value(L, to, -1, path, max_bytes, depth);
            lua_pop(L, 2);
            return;
        }
        lua_pop(L, 2);
    }
    const auto length = path.size();
    const auto items = lua_rawlen(L, index);
    std::size_t entries{};
    std::vector<std::string_view> names; // The table keeps the strings alive.
    for (lua_pushnil(L); lua_next(L, index); lua_pop(L, 1)) {
        ++entries;
        if (lua_type(L, -2) != LUA_TSTRING) continue;
        std::size_t size{};
        const char* name = lua_tolstring(L, -2, &size);
        names.emplace_back(name, size);
        if (names.size() > max_bytes) reject_value(L, path, "is too large");
    }
    if (names.empty() && entries == items) {
        to.list(items);
        for (lua_Unsigned item = 1; item <= items; ++item) {
            lua_rawgeti(L, index, static_cast<lua_Integer>(item));
            path += '[' + std::to_string(item) + ']';
            write_value(L, to, -1, path, max_bytes, depth + 1);
            path.resize(length);
            lua_pop(L, 1);
        }
        return;
    }
    if (names.size() != entries)
        reject_value(L, path, "must be a plain list without gaps, or a table with only text keys");
    std::ranges::sort(names); // The order of the keys in a Lua table means nothing.
    to.record(names.size());
    for (const auto name : names) {
        to.text(name);
        lua_pushlstring(L, name.data(), name.size());
        lua_rawget(L, index);
        (path += '.') += name.substr(0, 64);
        write_value(L, to, -1, path, max_bytes, depth + 1);
        path.resize(length);
        lua_pop(L, 1);
    }
}

// Errors reported by KJ

int failure_text(lua_State* L) {
    lua_settop(L, 1);
    const auto field = [&](const char* name) -> std::string {
        lua_pushstring(L, name);
        lua_rawget(L, 1);
        std::string text;
        if (lua_isstring(L, -1)) text = lua_tostring(L, -1);
        lua_pop(L, 1);
        return text;
    };
    std::string text;
    if (const auto operation = field("operation"); !operation.empty()) text += operation + ": ";
    text += field("message");
    if (const auto name = field("field"); !name.empty()) {
        text += " (" + name;
        if (const auto expected = field("expected"); !expected.empty()) text += ": expected " + expected;
        if (const auto received = field("received"); !received.empty()) text += ", received " + received;
        text += ')';
    }
    if (const auto line = field("line"); !line.empty()) text += ", line " + line;
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

void push_failure(lua_State* L, const Failure& failure) {
    lua_createtable(L, 0, 7);
    const auto set = [&](const char* name, const std::string& text) {
        if (text.empty()) return;
        lua_pushlstring(L, text.data(), text.size());
        lua_setfield(L, -2, name);
    };
    std::string module;
    const int line = current_line(L, &module);
    set("code", failure.code);
    set("message", module.empty() ? failure.message : failure.message + " (in " + module + ')');
    set("operation", failure.operation);
    set("field", failure.field);
    set("expected", failure.expected);
    set("received", failure.received);
    if (line) {
        lua_pushinteger(L, line);
        lua_setfield(L, -2, "line");
    }
    lua_rawgetp(L, LUA_REGISTRYINDEX, &failure_key);
    lua_setmetatable(L, -2);
}

int call_host(lua_State* L) {
    auto& state = host(L);
    Writer frame(FrameKind::call);
    const auto function = lua_tointeger(L, lua_upvalueindex(1));
    frame.integer(function);
    const int count = lua_gettop(L);
    frame.list(static_cast<std::size_t>(count));
    for (int index = 1; index <= count; ++index) {
        std::string path = "argument " + std::to_string(index);
        write_value(L, frame, index, path, max_frame_from_child / 2);
    }
    if (frame.size() > max_frame_from_child) return luaL_error(L, "the arguments are too large for one call");
    const auto before = Clock::now();
    const auto answer = state.exchange(frame.take());
    const auto wait = Clock::now() - before;
    state.waited += wait;
    if (function >= state.listening_from) state.listened += wait;
    Reader reader(answer.payload);
    if (answer.kind == FrameKind::fault) {
        push_failure(L, reader.failure());
        return lua_error(L);
    }
    if (answer.kind != FrameKind::reply) throw ProtocolError("Unexpected answer to a call");
    const auto results = reader.list();
    luaL_checkstack(L, static_cast<int>(std::min<std::size_t>(results, 1'000'000)), "too many results");
    for (std::size_t index = 0; index < results; ++index) push_value(L, reader);
    reader.end();
    return static_cast<int>(results);
}

// require: runs another script of the project once and keeps what it returned.
int load_module(lua_State* L) {
    const char* const name = luaL_checkstring(L, 1);
    lua_settop(L, 1);
    lua_rawgetp(L, LUA_REGISTRYINDEX, &module_key); // 2
    lua_pushvalue(L, 1);
    if (lua_rawget(L, 2) != LUA_TNIL) {
        if (lua_touserdata(L, -1) == &module_key) return luaL_error(L, "the script '%s' requires itself", name);
        return 1;
    }
    lua_pop(L, 1);
    lua_pushvalue(L, lua_upvalueindex(1)); // Asks KJ.
    lua_pushvalue(L, 1);
    lua_call(L, 1, 1); // 3
    std::size_t size{};
    const char* const source = lua_tolstring(L, 3, &size);
    if (!source) return luaL_error(L, "the script '%s' has no text", name);
    lua_pushfstring(L, "=%s", name); // 4
    // Its error names the module and the line.
    if (luaL_loadbufferx(L, source, size, lua_tostring(L, 4), "t") != LUA_OK) return lua_error(L);
    lua_pushvalue(L, 1);
    lua_pushlightuserdata(L, const_cast<char*>(&module_key));
    lua_rawset(L, 2);
    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        lua_pushvalue(L, 1); // Not loaded, so a script that catches the error can ask again.
        lua_pushnil(L);
        lua_rawset(L, 2);
        return lua_error(L);
    }
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushboolean(L, true);
    }
    lua_pushvalue(L, 1);
    lua_pushvalue(L, -2);
    lua_rawset(L, 2);
    return 1;
}

// State

struct Program {
    std::string_view source;
    bool check_only{};
    Writer finished{FrameKind::finished};
};

void remove_global(lua_State* L, const char* name) {
    lua_pushnil(L);
    lua_setglobal(L, name);
}

void open_libraries(lua_State* L, std::int64_t seed) {
    for (const auto& [name, open] : std::initializer_list<luaL_Reg>{{LUA_GNAME, luaopen_base}, {LUA_COLIBNAME, luaopen_coroutine},
             {LUA_TABLIBNAME, luaopen_table}, {LUA_STRLIBNAME, luaopen_string}, {LUA_MATHLIBNAME, luaopen_math}, {LUA_UTF8LIBNAME, luaopen_utf8}}) {
        luaL_requiref(L, name, open, 1);
        lua_pop(L, 1);
    }
    for (const auto* name : {"load", "loadfile", "dofile", "collectgarbage", "warn"}) remove_global(L, name);
    lua_register(L, "print", guarded<script_print>);
    lua_register(L, "tostring", script_tostring);

    lua_getglobal(L, LUA_STRLIBNAME);
    lua_pushnil(L);
    lua_setfield(L, -2, "dump");
    lua_getfield(L, -1, "format");
    original_format = lua_tocfunction(L, -1);
    lua_pushcfunction(L, guarded<script_format>);
    lua_setfield(L, -3, "format");
    lua_pop(L, 2);

    lua_getglobal(L, LUA_MATHLIBNAME);
    lua_getfield(L, -1, "randomseed");
    original_seed = lua_tocfunction(L, -1);
    lua_pushvalue(L, -1);
    lua_pushinteger(L, seed);
    lua_call(L, 1, 0);
    lua_getupvalue(L, -1, 1);
    lua_pushcclosure(L, script_randomseed, 1);
    lua_setfield(L, -3, "randomseed");
    lua_pop(L, 2);
}

// Creates `kj.tracks.add` for the name "tracks.add".
void bind_function(lua_State* L, std::string_view name, lua_Integer index) {
    lua_getglobal(L, "kj");
    for (auto dot = name.find('.'); dot != std::string_view::npos; dot = name.find('.')) {
        lua_pushlstring(L, name.data(), dot);
        if (lua_rawget(L, -2) == LUA_TNIL) {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushlstring(L, name.data(), dot);
            lua_pushvalue(L, -2);
            lua_rawset(L, -4);
        }
        lua_remove(L, -2);
        name.remove_prefix(dot + 1);
    }
    lua_pushlstring(L, name.data(), name.size());
    lua_pushinteger(L, index);
    lua_pushcclosure(L, guarded<call_host>, 1);
    lua_rawset(L, -3);
    lua_pop(L, 1);
}

int prepare(lua_State* L) {
    auto& reader = *static_cast<Reader*>(lua_touserdata(L, 1));
    auto& program = *static_cast<Program*>(lua_touserdata(L, 2));
    auto& state = host(L);

    lua_newtable(L); // Labels, with weak keys.
    lua_createtable(L, 0, 1);
    lua_pushliteral(L, "k");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &label_key);
    lua_createtable(L, 0, 2);
    lua_pushcfunction(L, guarded<failure_text>);
    lua_setfield(L, -2, "__tostring");
    lua_pushboolean(L, false);
    lua_setfield(L, -2, "__metatable");
    lua_rawsetp(L, LUA_REGISTRYINDEX, &failure_key);

    lua_newtable(L);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &module_key);

    lua_newtable(L);
    push_value(L, reader, true);
    lua_setfield(L, -2, "args");
    for (auto constants = reader.record(); constants > 0; --constants) {
        const auto name = reader.text();
        lua_pushlstring(L, name.data(), name.size());
        push_value(L, reader, true);
        lua_rawset(L, -3);
    }
    const auto seed = reader.integer();
    lua_pushinteger(L, seed);
    lua_setfield(L, -2, "seed");
    lua_pushcfunction(L, script_random);
    lua_setfield(L, -2, "random");
    lua_setglobal(L, "kj");
    open_libraries(L, seed);

    program.check_only = reader.boolean();
    state.script_limit = milliseconds(reader.integer());
    state.total_limit = milliseconds(reader.integer());
    state.memory_limit = static_cast<std::size_t>(reader.integer());
    state.printed_limit = static_cast<std::size_t>(reader.integer());
    const auto functions = reader.list();
    for (std::size_t index = 0; index < functions; ++index) {
        const auto name = reader.text();
        if (name == "require") { // The one function outside `kj`. KJ answers with the text of a module.
            lua_pushinteger(L, static_cast<lua_Integer>(index));
            lua_pushcclosure(L, guarded<call_host>, 1);
            lua_pushcclosure(L, load_module, 1);
            lua_setglobal(L, "require");
        } else {
            bind_function(L, name, static_cast<lua_Integer>(index));
        }
    }
    state.listening_from = static_cast<lua_Integer>(functions) - reader.integer();
    reader.end();
    return 0;
}

int write_result(lua_State* L) {
    auto& to = *static_cast<Writer*>(lua_touserdata(L, 2));
    std::string path = "the returned value";
    write_value(L, to, 1, path, max_result_frame);
    return 0;
}

// Splits "script:12: text" into its line and text.
void split_position(Failure& failure) {
    std::string_view text = failure.message;
    if (!text.starts_with(chunk_prefix)) return;
    text.remove_prefix(chunk_prefix.size());
    std::int64_t line{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), line);
    if (error != std::errc{}) return;
    text.remove_prefix(static_cast<std::size_t>(end - text.data()));
    if (!text.starts_with(": ")) return;
    failure.line = line;
    failure.message = std::string(text.substr(2));
}

// Describes the error on top of the stack.
int describe_error(lua_State* L) {
    auto& failure = *static_cast<Failure*>(lua_touserdata(L, 2));
    if (lua_istable(L, 1) && lua_getmetatable(L, 1)) {
        lua_rawgetp(L, LUA_REGISTRYINDEX, &failure_key);
        if (lua_rawequal(L, -1, -2)) {
            for (const auto& [name, part] : std::initializer_list<std::pair<const char*, std::string*>>{{"code", &failure.code},
                     {"message", &failure.message}, {"operation", &failure.operation}, {"field", &failure.field},
                     {"expected", &failure.expected}, {"received", &failure.received}}) {
                lua_pushstring(L, name);
                lua_rawget(L, 1);
                if (const char* text = lua_tostring(L, -1)) *part = text;
                lua_pop(L, 1);
            }
            lua_pushliteral(L, "line");
            lua_rawget(L, 1);
            if (lua_isinteger(L, -1)) failure.line = lua_tointeger(L, -1);
            return 0;
        }
    }
    push_text(L, 1);
    std::size_t size{};
    const char* text = lua_tolstring(L, -1, &size);
    failure.message.assign(text, std::min<std::size_t>(size, 4096));
    split_position(failure);
    return 0;
}

std::string failed_frame(lua_State* L, int status, const char* code) {
    auto& state = host(L);
    Failure failure;
    if (state.expired) {
        failure = {.code = "script_time", .message = "The script ran out of time"};
    } else if (status == LUA_ERRMEM) {
        failure = {.code = "script_memory", .message = "The script ran out of memory"};
    } else {
        lua_pushcfunction(L, guarded<describe_error>);
        lua_insert(L, -2);
        lua_pushlightuserdata(L, &failure);
        if (lua_pcall(L, 2, 0, 0) != LUA_OK) failure.message = "The script failed, and its error could not be read";
        if (failure.message == "not enough memory") failure = {.code = "script_memory", .message = "The script ran out of memory"};
        if (failure.code.empty()) failure.code = code;
    }
    if (!failure.line) failure.line = state.line;
    Writer frame(FrameKind::failed);
    frame.failure(failure);
    frame.text(state.printed);
    frame.boolean(state.printed_cut);
    return frame.take();
}

} // namespace

std::string run_program(std::string_view start_payload, const Exchange& exchange) {
    Reader reader(start_payload);
    if (reader.integer() != protocol_version) throw ProtocolError("KJ and its script program have different versions");
    // The real limit follows in the frame. Preparing the state is KJ's own work and must not fail on a small one.
    static Host state{.exchange = exchange, .memory_limit = std::size_t{256} * 1024 * 1024};
    Program program;
    program.source = reader.text();

    constexpr unsigned table_seed = 0x4b4a; // Fixed, so pairs has the same order in every process.
    lua_State* const L = lua_newstate(allocate, &state, table_seed);
    if (!L) throw std::bad_alloc();
    lua_pushcfunction(L, guarded<prepare>);
    lua_pushlightuserdata(L, &reader);
    lua_pushlightuserdata(L, &program);
    if (lua_pcall(L, 2, 0, 0) != LUA_OK) return failed_frame(L, LUA_ERRMEM, "script_memory");

    lua_pushcfunction(L, remember_line);
    if (const int status = luaL_loadbufferx(L, program.source.data(), program.source.size(), chunk_name.data(), "t"); status != LUA_OK)
        return failed_frame(L, status, "script_syntax");
    if (program.check_only) {
        program.finished.nil();
    } else {
        state.started = Clock::now();
        lua_sethook(L, check_time, LUA_MASKCOUNT, hook_interval);
        const int status = lua_pcall(L, 0, 1, 1);
        lua_sethook(L, nullptr, 0, 0);
        if (status != LUA_OK || state.expired) return failed_frame(L, status, "script_error");
        state.line = 0;
        lua_pushcfunction(L, guarded<write_result>);
        lua_insert(L, -2);
        lua_pushlightuserdata(L, &program.finished);
        if (const int written = lua_pcall(L, 2, 0, 0); written != LUA_OK) return failed_frame(L, written, "script_result");
    }
    program.finished.text(state.printed);
    program.finished.boolean(state.printed_cut);
    return program.finished.take();
}

} // namespace kj::script
