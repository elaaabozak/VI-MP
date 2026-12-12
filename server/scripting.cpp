// VI-MP server resources: Lua 5.4 scripts (see scripting.hpp and resources/README.md).
// Part of VI-MP (GPL-3.0-or-later). Lua: lua/ (MIT, Lua.org, PUC-Rio).
#include "scripting.hpp"

extern "C"
{
#include "lua/lauxlib.h"
#include "lua/lua.h"
#include "lua/lualib.h"
}

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>   // LoadResourceImage: pictures decoded here, so the players' games never decode files
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#endif

namespace fs = std::filesystem;

namespace vimp::script
{
    namespace
    {
        // --- Values passed between resources (each has its own Lua state) and to JSON -------------------
        struct Value
        {
            enum Kind { Nil, Bool, Int, Num, Str, Tab } kind = Nil;
            bool b = false;
            long long i = 0;
            double n = 0;
            std::string s;
            std::vector<std::pair<Value, Value>> tab;

            static Value Of(const std::string& text) { Value v; v.kind = Str; v.s = text; return v; }
            static Value Of(long long x) { Value v; v.kind = Int; v.i = x; return v; }
        };

        Value ToValue(lua_State* L, int idx, int depth = 0)
        {
            Value v;
            idx = lua_absindex(L, idx);
            switch (lua_type(L, idx))
            {
            case LUA_TBOOLEAN: v.kind = Value::Bool; v.b = lua_toboolean(L, idx) != 0; break;
            case LUA_TNUMBER:
                if (lua_isinteger(L, idx)) { v.kind = Value::Int; v.i = lua_tointeger(L, idx); }
                else { v.kind = Value::Num; v.n = lua_tonumber(L, idx); }
                break;
            case LUA_TSTRING: { size_t len = 0; const char* p = lua_tolstring(L, idx, &len); v.kind = Value::Str; v.s.assign(p, len); break; }
            case LUA_TTABLE:
                v.kind = Value::Tab;
                if (depth > 16)
                    break;
                lua_pushnil(L);
                while (lua_next(L, idx))
                {
                    const int kt = lua_type(L, -2);
                    if (kt == LUA_TNUMBER || kt == LUA_TSTRING || kt == LUA_TBOOLEAN)
                    {
                        Value val = ToValue(L, -1, depth + 1);
                        if (val.kind != Value::Nil)
                            v.tab.emplace_back(ToValue(L, -2, depth + 1), std::move(val));
                    }
                    lua_pop(L, 1);
                }
                break;
            default: break;   // functions, userdata, threads: not passed on
            }
            return v;
        }

        void Push(lua_State* L, const Value& v)
        {
            switch (v.kind)
            {
            case Value::Nil: lua_pushnil(L); break;
            case Value::Bool: lua_pushboolean(L, v.b); break;
            case Value::Int: lua_pushinteger(L, v.i); break;
            case Value::Num: lua_pushnumber(L, v.n); break;
            case Value::Str: lua_pushlstring(L, v.s.data(), v.s.size()); break;
            case Value::Tab:
                lua_createtable(L, 0, static_cast<int>(v.tab.size()));
                for (const auto& [k, val] : v.tab)
                {
                    Push(L, k);
                    Push(L, val);
                    lua_settable(L, -3);
                }
                break;
            }
        }

        // A table whose keys are exactly 1..n: a JSON array.
        bool IsArray(const Value& v)
        {
            std::vector<bool> seen(v.tab.size() + 1, false);
            for (const auto& [k, val] : v.tab)
            {
                if (k.kind != Value::Int || k.i < 1 || k.i > static_cast<long long>(v.tab.size()) || seen[static_cast<size_t>(k.i)])
                    return false;
                seen[static_cast<size_t>(k.i)] = true;
            }
            return true;
        }

        void JsonString(std::string& out, const std::string& s)
        {
            out += '"';
            for (const unsigned char c : s)
            {
                switch (c)
                {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
                    else out += static_cast<char>(c);
                }
            }
            out += '"';
        }

        std::string KeyText(const Value& k)
        {
            if (k.kind == Value::Str) return k.s;
            if (k.kind == Value::Int) return std::to_string(k.i);
            if (k.kind == Value::Bool) return k.b ? "true" : "false";
            char b[32];
            std::snprintf(b, sizeof(b), "%.17g", k.n);
            return b;
        }

        void ToJson(std::string& out, const Value& v)
        {
            switch (v.kind)
            {
            case Value::Nil: out += "null"; break;
            case Value::Bool: out += v.b ? "true" : "false"; break;
            case Value::Int: out += std::to_string(v.i); break;
            case Value::Num:
                if (!std::isfinite(v.n)) out += "null";
                else { char b[32]; std::snprintf(b, sizeof(b), "%.17g", v.n); out += b; }
                break;
            case Value::Str: JsonString(out, v.s); break;
            case Value::Tab:
                if (IsArray(v))
                {
                    std::vector<const Value*> items(v.tab.size());
                    for (const auto& [k, val] : v.tab)
                        items[static_cast<size_t>(k.i - 1)] = &val;
                    out += '[';
                    for (size_t i = 0; i < items.size(); ++i)
                    {
                        if (i) out += ',';
                        ToJson(out, *items[i]);
                    }
                    out += ']';
                }
                else
                {
                    out += '{';
                    bool first = true;
                    for (const auto& [k, val] : v.tab)
                    {
                        if (!first) out += ',';
                        first = false;
                        JsonString(out, KeyText(k));
                        out += ':';
                        ToJson(out, val);
                    }
                    out += '}';
                }
                break;
            }
        }

        struct JsonReader
        {
            const std::string& t;
            size_t p = 0;
            int depth = 0;
            void Ws() { while (p < t.size() && (t[p] == ' ' || t[p] == '\t' || t[p] == '\n' || t[p] == '\r')) ++p; }
            static void Utf8(std::string& out, unsigned cp)
            {
                if (cp < 0x80) out += static_cast<char>(cp);
                else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                else if (cp < 0x10000) { out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                else { out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
            }
            bool Hex4(unsigned& cp)
            {
                if (p + 4 > t.size()) return false;
                cp = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const char c = t[p++];
                    cp <<= 4;
                    if (c >= '0' && c <= '9') cp |= c - '0';
                    else if (c >= 'a' && c <= 'f') cp |= c - 'a' + 10;
                    else if (c >= 'A' && c <= 'F') cp |= c - 'A' + 10;
                    else return false;
                }
                return true;
            }
            bool Str(std::string& out)
            {
                if (p >= t.size() || t[p] != '"') return false;
                ++p;
                while (p < t.size() && t[p] != '"')
                {
                    char c = t[p++];
                    if (c != '\\') { out += c; continue; }
                    if (p >= t.size()) return false;
                    c = t[p++];
                    switch (c)
                    {
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'u':
                    {
                        unsigned cp = 0;
                        if (!Hex4(cp)) return false;
                        if (cp >= 0xD800 && cp < 0xDC00 && p + 6 <= t.size() && t[p] == '\\' && t[p + 1] == 'u')
                        {
                            p += 2;
                            unsigned lo = 0;
                            if (!Hex4(lo)) return false;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                        Utf8(out, cp);
                        break;
                    }
                    default: out += c;
                    }
                }
                if (p >= t.size()) return false;
                ++p;
                return true;
            }
            bool Read(Value& v)
            {
                if (++depth > 64) return false;
                Ws();
                if (p >= t.size()) return false;
                const char c = t[p];
                bool ok = true;
                if (c == '{')
                {
                    v.kind = Value::Tab;
                    ++p;
                    Ws();
                    if (p < t.size() && t[p] == '}') ++p;
                    else
                        for (;;)
                        {
                            Ws();
                            std::string key;
                            if (!Str(key)) { ok = false; break; }
                            Ws();
                            if (p >= t.size() || t[p++] != ':') { ok = false; break; }
                            Value val;
                            if (!Read(val)) { ok = false; break; }
                            if (val.kind != Value::Nil) v.tab.emplace_back(Value::Of(key), std::move(val));
                            Ws();
                            if (p < t.size() && t[p] == ',') { ++p; continue; }
                            if (p < t.size() && t[p] == '}') { ++p; break; }
                            ok = false;
                            break;
                        }
                }
                else if (c == '[')
                {
                    v.kind = Value::Tab;
                    ++p;
                    Ws();
                    long long n = 0;
                    if (p < t.size() && t[p] == ']') ++p;
                    else
                        for (;;)
                        {
                            Value val;
                            if (!Read(val)) { ok = false; break; }
                            ++n;
                            if (val.kind != Value::Nil) v.tab.emplace_back(Value::Of(n), std::move(val));
                            Ws();
                            if (p < t.size() && t[p] == ',') { ++p; continue; }
                            if (p < t.size() && t[p] == ']') { ++p; break; }
                            ok = false;
                            break;
                        }
                }
                else if (c == '"') { v.kind = Value::Str; ok = Str(v.s); }
                else if (t.compare(p, 4, "true") == 0) { v.kind = Value::Bool; v.b = true; p += 4; }
                else if (t.compare(p, 5, "false") == 0) { v.kind = Value::Bool; v.b = false; p += 5; }
                else if (t.compare(p, 4, "null") == 0) { v.kind = Value::Nil; p += 4; }
                else
                {
                    const size_t start = p;
                    bool real = false;
                    while (p < t.size() && (std::isdigit(static_cast<unsigned char>(t[p])) || t[p] == '-' || t[p] == '+' || t[p] == '.' || t[p] == 'e' || t[p] == 'E'))
                    {
                        if (t[p] == '.' || t[p] == 'e' || t[p] == 'E') real = true;
                        ++p;
                    }
                    if (p == start) ok = false;
                    else
                    {
                        const std::string num = t.substr(start, p - start);
                        char* end = nullptr;
                        if (!real)
                        {
                            errno = 0;
                            const long long x = std::strtoll(num.c_str(), &end, 10);
                            if (errno == 0 && end && !*end) { v.kind = Value::Int; v.i = x; }
                            else real = true;
                        }
                        if (real)
                        {
                            v.kind = Value::Num;
                            v.n = std::strtod(num.c_str(), &end);
                            ok = end && !*end;
                        }
                    }
                }
                --depth;
                return ok;
            }
        };

        // --- Resources ------------------------------------------------------------------------------------
        struct Resource
        {
            std::string name;
            fs::path dir;
            lua_State* L = nullptr;
            bool stopping = false;
            std::vector<std::pair<std::string, std::string>> clientFiles;   // client + shared scripts: (file, code)
        };

        struct Command
        {
            Resource* res;
            int ref;
            bool restricted;
            std::string name;
        };

        struct Sleeper
        {
            Resource* res;
            int threadRef;      // the coroutine (registry of res->L)
            long long wake;     // ms (Now())
            int source;         // the global "source" when it went to sleep
        };

        std::recursive_mutex g_mx;
        Host* g_host = nullptr;
        fs::path g_dir;
        std::map<std::string, std::unique_ptr<Resource>> g_res;   // running, by name
        std::map<std::string, Command> g_cmds;                     // by lower-case name
        std::vector<Sleeper> g_sleepers;
        std::vector<char> g_cancel;            // one flag per event being dispatched (nested)
        std::vector<long long> g_hitDamage;    // the damage of each VI-MP:playerHit being dispatched (SetHitDamage)
        std::vector<std::string> g_toStop;     // StopResource from a script: done at the next Tick
        std::map<int, std::string> g_kicks;    // playerConnecting's setKickReason targets, by token
        std::set<std::string> g_netEvents;     // events a player's game may raise (RegisterNetEvent)
        int g_nextKick = 0;
        const auto g_t0 = std::chrono::steady_clock::now();

        long long Now()
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_t0).count();
        }

        std::string Lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }

        void Log(const std::string& line)
        {
            if (g_host)
                g_host->Log(line);
        }

        Resource* Self(lua_State* L)
        {
            lua_getfield(L, LUA_REGISTRYINDEX, "vimp.res");
            auto* r = static_cast<Resource*>(lua_touserdata(L, -1));
            lua_pop(L, 1);
            return r;
        }

        int ToPlayer(lua_State* L, int idx)
        {
            if (lua_type(L, idx) == LUA_TSTRING)
                return std::atoi(lua_tostring(L, idx));
            return static_cast<int>(luaL_optinteger(L, idx, 0));
        }

        void SetSource(lua_State* L, int source)
        {
            lua_pushinteger(L, source);
            lua_setglobal(L, "source");
        }

        int GetSource(lua_State* L)
        {
            lua_getglobal(L, "source");
            const int s = static_cast<int>(lua_tointeger(L, -1));
            lua_pop(L, 1);
            return s;
        }

        // Runs (or goes on with) a coroutine of res whose thread object is on top of res->L; it is popped.
        // A yield is Wait(ms): the coroutine is kept and woken later.
        void Resume(Resource* res, lua_State* co, int nargs, int source)
        {
            lua_State* L = res->L;
            SetSource(L, source);
            int nres = 0;
            const int st = lua_resume(co, L, nargs, &nres);
            if (st == LUA_YIELD)
            {
                long long ms = nres > 0 && lua_isnumber(co, -1) ? static_cast<long long>(lua_tonumber(co, -1)) : 0;
                lua_pop(co, nres);
                ms = std::max(0LL, ms);
                const int ref = luaL_ref(L, LUA_REGISTRYINDEX);   // pops the thread object
                g_sleepers.push_back({ res, ref, Now() + ms, source });
                return;
            }
            if (st != LUA_OK)
            {
                const char* msg = lua_tostring(co, -1);
                luaL_traceback(L, co, msg ? msg : "(error object is not a string)", 0);
                Log("[" + res->name + "] SCRIPT ERROR: " + std::string(lua_tostring(L, -1)));
                lua_pop(L, 1);
            }
            lua_pop(L, 1);   // the thread
        }

        // Starts fn (on top of 'from', a thread of res's state, popped there) in a new coroutine, with the
        // values and the extra pushed args. 'from' is the running coroutine when a script asks for it.
        using PushExtra = int (*)(lua_State* co, void* ctx);
        void Run(Resource* res, lua_State* from, const std::vector<Value>& args, int source, PushExtra extra = nullptr, void* ctx = nullptr)
        {
            lua_State* L = res->L;
            lua_State* co = lua_newthread(L);   // L top: the thread
            if (from == L)
                lua_insert(L, -2);               // [thread, fn]
            lua_xmove(from, co, 1);              // fn moved from 'from' to co; L top: the thread
            for (const Value& v : args)
                Push(co, v);
            int n = static_cast<int>(args.size());
            if (extra)
                n += extra(co, ctx);
            Resume(res, co, n, source);
        }

        std::vector<Resource*> RunningList()
        {
            std::vector<Resource*> v;
            for (auto& [n, r] : g_res)
                if (!r->stopping)
                    v.push_back(r.get());
            return v;
        }

        // An event to every running resource's handlers. False when one called CancelEvent().
        bool Dispatch(const std::string& name, const std::vector<Value>& args, int source, PushExtra extra = nullptr, void* ctx = nullptr)
        {
            g_cancel.push_back(0);
            for (Resource* r : RunningList())
            {
                lua_State* L = r->L;
                lua_getfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
                if (lua_getfield(L, -1, name.c_str()) != LUA_TTABLE)
                {
                    lua_pop(L, 2);
                    continue;
                }
                // The handlers in the order they were added (their ids).
                std::vector<lua_Integer> ids;
                lua_pushnil(L);
                while (lua_next(L, -2))
                {
                    if (lua_isinteger(L, -2))
                        ids.push_back(lua_tointeger(L, -2));
                    lua_pop(L, 1);
                }
                std::sort(ids.begin(), ids.end());
                for (const lua_Integer id : ids)
                {
                    if (lua_rawgeti(L, -1, id) != LUA_TFUNCTION)
                    {
                        lua_pop(L, 1);
                        continue;
                    }
                    Run(r, L, args, source, extra, ctx);
                }
                lua_pop(L, 2);
            }
            const bool canceled = g_cancel.back() != 0;
            g_cancel.pop_back();
            return !canceled;
        }

        std::vector<Value> ArgsFrom(lua_State* L, int first)
        {
            std::vector<Value> v;
            for (int i = first; i <= lua_gettop(L); ++i)
                v.push_back(ToValue(L, i));
            return v;
        }

        // --- The functions resources get --------------------------------------------------------------
        int L_print(lua_State* L)
        {
            std::string line;
            for (int i = 1; i <= lua_gettop(L); ++i)
            {
                if (i > 1) line += '\t';
                line += luaL_tolstring(L, i, nullptr);
                lua_pop(L, 1);
            }
            Log("[" + Self(L)->name + "] " + line);
            return 0;
        }

        int L_AddEventHandler(lua_State* L)
        {
            const char* name = luaL_checkstring(L, 1);
            luaL_checktype(L, 2, LUA_TFUNCTION);
            lua_getfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
            if (lua_getfield(L, -1, name) != LUA_TTABLE)
            {
                lua_pop(L, 1);
                lua_newtable(L);
                lua_pushvalue(L, -1);
                lua_setfield(L, -3, name);
            }
            lua_getfield(L, LUA_REGISTRYINDEX, "vimp.nextHandler");
            const lua_Integer id = lua_tointeger(L, -1) + 1;
            lua_pop(L, 1);
            lua_pushinteger(L, id);
            lua_setfield(L, LUA_REGISTRYINDEX, "vimp.nextHandler");
            lua_pushvalue(L, 2);
            lua_rawseti(L, -2, id);
            lua_pop(L, 2);
            // The event data: { key = name, id = id }, for RemoveEventHandler.
            lua_createtable(L, 0, 2);
            lua_pushstring(L, name);
            lua_setfield(L, -2, "key");
            lua_pushinteger(L, id);
            lua_setfield(L, -2, "id");
            return 1;
        }

        int L_RemoveEventHandler(lua_State* L)
        {
            luaL_checktype(L, 1, LUA_TTABLE);
            lua_getfield(L, 1, "key");
            lua_getfield(L, 1, "id");
            const char* name = lua_tostring(L, -2);
            const lua_Integer id = lua_tointeger(L, -1);
            if (name)
            {
                lua_getfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
                if (lua_getfield(L, -1, name) == LUA_TTABLE)
                {
                    lua_pushnil(L);
                    lua_rawseti(L, -2, id);
                }
            }
            return 0;
        }

        int L_RegisterNetEvent(lua_State* L)
        {
            // Players' games may raise it (TriggerServerEvent); with a function it is also a handler.
            g_netEvents.insert(luaL_checkstring(L, 1));
            if (lua_isfunction(L, 2))
                return L_AddEventHandler(L);
            return 0;
        }

        int L_TriggerEvent(lua_State* L)
        {
            const std::string name = luaL_checkstring(L, 1);
            Dispatch(name, ArgsFrom(L, 2), GetSource(L));
            return 0;
        }

        int L_CancelEvent(lua_State*)
        {
            if (!g_cancel.empty())
                g_cancel.back() = 1;
            return 0;
        }

        // SetHitDamage(n): in a 'VI-MP:playerHit' handler, the damage this hit does (0: none).
        int L_SetHitDamage(lua_State* L)
        {
            const lua_Number n = luaL_checknumber(L, 1);
            if (!g_hitDamage.empty())
                g_hitDamage.back() = n <= 0 ? 0 : n >= 100000 ? 100000 : static_cast<long long>(n + 0.5);
            return 0;
        }

        int L_WasEventCanceled(lua_State* L)
        {
            lua_pushboolean(L, !g_cancel.empty() && g_cancel.back());
            return 1;
        }

        // The text of a chat line from chat:addMessage's argument ({ args = { author, text } } or a string).
        bool ChatFromArgs(const std::vector<Value>& a, std::string& author, std::string& text)
        {
            if (a.empty())
                return false;
            if (a[0].kind == Value::Str)
            {
                author = "*";
                text = a[0].s;
                return true;
            }
            if (a[0].kind != Value::Tab)
                return false;
            for (const auto& [k, v] : a[0].tab)
                if (k.kind == Value::Str && k.s == "args" && v.kind == Value::Tab)
                {
                    std::vector<std::string> parts;
                    for (long long i = 1;; ++i)
                    {
                        const auto it = std::find_if(v.tab.begin(), v.tab.end(), [&](auto& kv) { return kv.first.kind == Value::Int && kv.first.i == i; });
                        if (it == v.tab.end())
                            break;
                        std::string s = it->second.kind == Value::Str ? it->second.s : KeyText(it->second);
                        parts.push_back(s);
                    }
                    if (parts.empty())
                        return false;
                    if (parts.size() == 1)
                    {
                        author = "*";
                        text = parts[0];
                    }
                    else
                    {
                        author = parts[0];
                        for (size_t i = 1; i < parts.size(); ++i)
                            text += (i > 1 ? " " : "") + parts[i];
                    }
                    return true;
                }
            return false;
        }

        int L_TriggerClientEvent(lua_State* L)
        {
            const std::string name = luaL_checkstring(L, 1);
            const int target = ToPlayer(L, 2);
            const std::vector<Value> args = ArgsFrom(L, 3);
            Value arr;
            arr.kind = Value::Tab;
            for (size_t i = 0; i < args.size(); ++i)
                arr.tab.emplace_back(Value::Of(static_cast<long long>(i + 1)), args[i]);
            std::string json;
            ToJson(json, arr);
            g_host->ClientEvent(target, name, json);
            // Our clients show chat lines: the chat resource's two events become them.
            std::string author, text;
            if (name == "chat:addMessage" && ChatFromArgs(args, author, text))
                g_host->Chat(target, author, text);
            else if (name == "chatMessage" && args.size() >= 3 && args[0].kind == Value::Str && args[2].kind == Value::Str)
                g_host->Chat(target, args[0].s.empty() ? "*" : args[0].s, args[2].s);
            return 0;
        }

        int L_RegisterCommand(lua_State* L)
        {
            const std::string name = Lower(luaL_checkstring(L, 1));
            luaL_checktype(L, 2, LUA_TFUNCTION);
            const bool restricted = lua_toboolean(L, 3) != 0;
            Resource* r = Self(L);
            if (const auto it = g_cmds.find(name); it != g_cmds.end())
            {
                if (it->second.res == r)
                    luaL_unref(L, LUA_REGISTRYINDEX, it->second.ref);
                else
                    Log("[" + r->name + "] command /" + name + " replaces the one of " + it->second.res->name);
            }
            lua_pushvalue(L, 2);
            g_cmds[name] = { r, luaL_ref(L, LUA_REGISTRYINDEX), restricted, name };
            return 0;
        }

        int L_ExecuteCommand(lua_State* L)
        {
            g_host->Console(luaL_checkstring(L, 1));
            return 0;
        }

        int L_GetPlayers(lua_State* L)
        {
            const std::vector<int> ids = g_host->Players();
            lua_createtable(L, static_cast<int>(ids.size()), 0);
            for (size_t i = 0; i < ids.size(); ++i)
            {
                lua_pushstring(L, std::to_string(ids[i]).c_str());   // the ids are given as strings
                lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
            }
            return 1;
        }

        int L_GetNumPlayerIndices(lua_State* L)
        {
            lua_pushinteger(L, static_cast<lua_Integer>(g_host->Players().size()));
            return 1;
        }

        int L_GetPlayerFromIndex(lua_State* L)
        {
            const std::vector<int> ids = g_host->Players();
            const lua_Integer i = luaL_checkinteger(L, 1);
            if (i < 0 || i >= static_cast<lua_Integer>(ids.size()))
                return 0;
            lua_pushstring(L, std::to_string(ids[static_cast<size_t>(i)]).c_str());
            return 1;
        }

        int L_GetPlayerName(lua_State* L)
        {
            const std::string n = g_host->PlayerName(ToPlayer(L, 1));
            if (n.empty())
                return 0;
            lua_pushstring(L, n.c_str());
            return 1;
        }

        int L_GetPlayerIdentifiers(lua_State* L)
        {
            const std::vector<std::string> ids = g_host->PlayerIdentifiers(ToPlayer(L, 1));
            lua_createtable(L, static_cast<int>(ids.size()), 0);
            for (size_t i = 0; i < ids.size(); ++i)
            {
                lua_pushstring(L, ids[i].c_str());
                lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
            }
            return 1;
        }

        int L_GetNumPlayerIdentifiers(lua_State* L)
        {
            lua_pushinteger(L, static_cast<lua_Integer>(g_host->PlayerIdentifiers(ToPlayer(L, 1)).size()));
            return 1;
        }

        int L_GetPlayerIdentifier(lua_State* L)   // (player, index from 0)
        {
            const std::vector<std::string> ids = g_host->PlayerIdentifiers(ToPlayer(L, 1));
            const lua_Integer i = luaL_optinteger(L, 2, 0);
            if (i < 0 || i >= static_cast<lua_Integer>(ids.size()))
                return 0;
            lua_pushstring(L, ids[static_cast<size_t>(i)].c_str());
            return 1;
        }

        int L_GetPlayerIdentifierByType(lua_State* L)   // (player, "discord")
        {
            const std::string kind = std::string(luaL_checkstring(L, 2)) + ":";
            for (const std::string& id : g_host->PlayerIdentifiers(ToPlayer(L, 1)))
                if (id.rfind(kind, 0) == 0)
                {
                    lua_pushstring(L, id.c_str());
                    return 1;
                }
            return 0;
        }

        int L_GetPlayerEndpoint(lua_State* L)
        {
            const std::string e = g_host->PlayerEndpoint(ToPlayer(L, 1));
            if (e.empty())
                return 0;
            lua_pushstring(L, e.c_str());
            return 1;
        }

        int L_GetPlayerPing(lua_State* L)
        {
            lua_pushinteger(L, 0);   // not measured yet
            return 1;
        }

        int L_GetPlayerPosition(lua_State* L)   // VI-MP: x, y, z of the player in game, or nothing
        {
            float x = 0, y = 0, z = 0;
            if (!g_host->PlayerPosition(ToPlayer(L, 1), x, y, z))
                return 0;
            lua_pushnumber(L, x);
            lua_pushnumber(L, y);
            lua_pushnumber(L, z);
            return 3;
        }

        int L_DropPlayer(lua_State* L)
        {
            g_host->DropPlayer(ToPlayer(L, 1), luaL_optstring(L, 2, "Dropped by the server."));
            return 0;
        }

        // Threads: a coroutine; Wait yields its delay.
        int L_CreateThread(lua_State* L)
        {
            luaL_checktype(L, 1, LUA_TFUNCTION);
            lua_pushvalue(L, 1);
            Run(Self(L), L, {}, GetSource(L));
            return 0;
        }

        int L_Wait(lua_State* L)
        {
            if (!lua_isyieldable(L))
                return luaL_error(L, "Wait can only be called in a thread (CreateThread) or an event handler");
            lua_settop(L, 1);
            if (!lua_isnumber(L, 1))
            {
                lua_pop(L, 1);
                lua_pushinteger(L, 0);
            }
            return lua_yield(L, 1);
        }

        int L_SetTimeout(lua_State* L)
        {
            const lua_Integer ms = luaL_checkinteger(L, 1);
            luaL_checktype(L, 2, LUA_TFUNCTION);
            Resource* r = Self(L);
            // A coroutine not started yet, asleep until then: waking it starts the function.
            lua_State* co = lua_newthread(L);
            lua_pushvalue(L, 2);
            lua_xmove(L, co, 1);
            const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
            g_sleepers.push_back({ r, ref, Now() + std::max<lua_Integer>(0, ms), GetSource(L) });
            return 0;
        }

        int L_GetGameTimer(lua_State* L)
        {
            lua_pushinteger(L, Now());
            return 1;
        }

        int L_GetConvar(lua_State* L)
        {
            lua_pushstring(L, g_host->Convar(luaL_checkstring(L, 1), luaL_optstring(L, 2, "")).c_str());
            return 1;
        }

        int L_GetConvarInt(lua_State* L)
        {
            const std::string v = g_host->Convar(luaL_checkstring(L, 1), "");
            lua_pushinteger(L, v.empty() ? luaL_optinteger(L, 2, 0) : std::atoll(v.c_str()));
            return 1;
        }

        int L_GetCurrentResourceName(lua_State* L)
        {
            lua_pushstring(L, Self(L)->name.c_str());
            return 1;
        }

        fs::path ResourceDir(const std::string& name)
        {
            return g_dir / fs::path(std::u8string(name.begin(), name.end()));
        }

        std::string Utf8(const fs::path& p)
        {
            const std::u8string s = p.u8string();
            return std::string(s.begin(), s.end());
        }

        int L_GetResourcePath(lua_State* L)
        {
            lua_pushstring(L, Utf8(ResourceDir(luaL_checkstring(L, 1))).c_str());
            return 1;
        }

        bool HasManifest(const fs::path& dir)
        {
            std::error_code ec;
            return fs::is_regular_file(dir / "fxmanifest.lua", ec) || fs::is_regular_file(dir / "__resource.lua", ec);
        }

        int L_GetResourceState(lua_State* L)
        {
            const std::string name = luaL_checkstring(L, 1);
            const auto it = g_res.find(name);
            lua_pushstring(L, it != g_res.end() ? (it->second->stopping ? "stopping" : "started") : HasManifest(ResourceDir(name)) ? "stopped" : "missing");
            return 1;
        }

        // A file inside a resource's folder (no way out of it).
        bool ResourceFile(const std::string& res, const std::string& file, fs::path& out)
        {
            const fs::path rel = fs::path(std::u8string(file.begin(), file.end())).lexically_normal();
            if (rel.empty() || rel.is_absolute() || rel.has_root_name() || *rel.begin() == "..")
                return false;
            out = ResourceDir(res) / rel;
            return true;
        }

        int L_LoadResourceFile(lua_State* L)
        {
            fs::path p;
            if (!ResourceFile(luaL_checkstring(L, 1), luaL_checkstring(L, 2), p))
                return 0;
            std::ifstream in(p, std::ios::binary);
            if (!in)
                return 0;
            const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            lua_pushlstring(L, data.data(), data.size());
            return 1;
        }

        std::string Base64(const unsigned char* p, size_t n)
        {
            static const char* const k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            out.reserve((n + 2) / 3 * 4);
            for (size_t i = 0; i < n; i += 3)
            {
                const unsigned v = (p[i] << 16) | ((i + 1 < n ? p[i + 1] : 0) << 8) | (i + 2 < n ? p[i + 2] : 0);
                out += k[(v >> 18) & 63];
                out += k[(v >> 12) & 63];
                out += i + 1 < n ? k[(v >> 6) & 63] : '=';
                out += i + 2 < n ? k[v & 63] : '=';
            }
            return out;
        }

        // LoadResourceImage(resource, file[, maxHeight]) -> pixels (base64 of premultiplied BGRA), width, height:
        // a .png / .jpg of the resource, made at most maxHeight (default 128, up to 1024) pixels high and 1024 wide, for the
        // games' SetOverlayImage. nil and why when it cannot be read.
        int L_LoadResourceImage(lua_State* L)
        {
            fs::path p;
            if (!ResourceFile(luaL_checkstring(L, 1), luaL_checkstring(L, 2), p))
            {
                lua_pushnil(L);
                lua_pushstring(L, "no such file in the resource");
                return 2;
            }
            const UINT maxH = static_cast<UINT>(std::max<lua_Integer>(8, std::min<lua_Integer>(1024, luaL_optinteger(L, 3, 128))));
#ifdef _WIN32
            const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            std::string error = "the picture could not be read (a .png or .jpg?)";
            std::vector<unsigned char> px;
            UINT w = 0, h = 0;
            IWICImagingFactory* f = nullptr;
            IWICBitmapDecoder* dec = nullptr;
            IWICBitmapFrameDecode* frame = nullptr;
            IWICBitmapScaler* scaler = nullptr;
            IWICFormatConverter* conv = nullptr;
            if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
                SUCCEEDED(f->CreateDecoderFromFilename(p.wstring().c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
                SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w && h)
            {
                IWICBitmapSource* src = frame;
                if (h > maxH || w > 1024)   // the games take 1024 x 1024 at most
                {
                    const double k = std::min(static_cast<double>(maxH) / h, 1024.0 / w);
                    const UINT nw = std::max<UINT>(1, static_cast<UINT>(w * k)), nh = std::max<UINT>(1, static_cast<UINT>(h * k));
                    if (SUCCEEDED(f->CreateBitmapScaler(&scaler)) && SUCCEEDED(scaler->Initialize(frame, nw, nh, WICBitmapInterpolationModeFant)))
                    {
                        src = scaler;
                        w = nw;
                        h = nh;
                    }
                }
                if (w <= 1024 && SUCCEEDED(f->CreateFormatConverter(&conv)) &&
                    SUCCEEDED(conv->Initialize(src, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                {
                    px.resize(static_cast<size_t>(w) * h * 4);
                    if (FAILED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(px.size()), px.data())))
                        px.clear();
                }
                else if (w > 1024)
                    error = "the picture is too wide";
            }
            for (IUnknown* u : std::initializer_list<IUnknown*>{ conv, scaler, frame, dec, f })
                if (u)
                    u->Release();
            if (SUCCEEDED(init))
                CoUninitialize();
            if (px.empty())
            {
                lua_pushnil(L);
                lua_pushstring(L, error.c_str());
                return 2;
            }
            const std::string b64 = Base64(px.data(), px.size());
            lua_pushlstring(L, b64.data(), b64.size());
            lua_pushinteger(L, w);
            lua_pushinteger(L, h);
            return 3;
#else
            (void)maxH;
            lua_pushnil(L);
            lua_pushstring(L, "pictures are read on Windows only");
            return 2;
#endif
        }

        int L_SaveResourceFile(lua_State* L)
        {
            fs::path p;
            size_t len = 0;
            const char* data = luaL_checklstring(L, 3, &len);
            const lua_Integer n = luaL_optinteger(L, 4, -1);
            if (n >= 0 && static_cast<size_t>(n) < len)
                len = static_cast<size_t>(n);
            bool ok = false;
            if (ResourceFile(luaL_checkstring(L, 1), luaL_checkstring(L, 2), p))
            {
                std::error_code ec;
                fs::create_directories(p.parent_path(), ec);
                std::ofstream out(p, std::ios::binary | std::ios::trunc);
                ok = static_cast<bool>(out.write(data, static_cast<std::streamsize>(len)));
            }
            lua_pushboolean(L, ok);
            return 1;
        }

        int L_StartResource(lua_State* L)
        {
            lua_pushboolean(L, Start(luaL_checkstring(L, 1)));
            return 1;
        }

        int L_StopResource(lua_State* L)
        {
            const std::string name = luaL_checkstring(L, 1);
            const bool running = g_res.count(name) != 0;
            if (running)
                g_toStop.push_back(name);   // never in the middle of its own code: at the next tick
            lua_pushboolean(L, running);
            return 1;
        }

        int L_json_encode(lua_State* L)
        {
            std::string out;
            ToJson(out, ToValue(L, 1));
            lua_pushlstring(L, out.data(), out.size());
            return 1;
        }

        int L_json_decode(lua_State* L)
        {
            const std::string text = luaL_checkstring(L, 1);
            JsonReader r{ text };
            Value v;
            if (!r.Read(v))
                return 0;
            r.Ws();
            if (r.p != text.size())
                return 0;
            Push(L, v);
            return 1;
        }

        // playerConnecting's setKickReason(reason) and deferrals.done(reason).
        int L_setKickReason(lua_State* L)
        {
            const int token = static_cast<int>(lua_tointeger(L, lua_upvalueindex(1)));
            if (const auto it = g_kicks.find(token); it != g_kicks.end())
                it->second = luaL_optstring(L, 1, "");
            return 0;
        }

        int L_noop(lua_State*) { return 0; }

        int PushConnecting(lua_State* co, void* ctx)
        {
            const int token = *static_cast<int*>(ctx);
            lua_pushinteger(co, token);
            lua_pushcclosure(co, L_setKickReason, 1);
            // deferrals: VI-MP does not hold players back; done(reason) still refuses them.
            lua_createtable(co, 0, 4);
            lua_pushcfunction(co, L_noop);
            lua_setfield(co, -2, "defer");
            lua_pushcfunction(co, L_noop);
            lua_setfield(co, -2, "update");
            lua_pushcfunction(co, L_noop);
            lua_setfield(co, -2, "presentCard");
            lua_pushinteger(co, token);
            lua_pushcclosure(co, L_setKickReason, 1);
            lua_setfield(co, -2, "done");
            return 2;
        }

        void Register(lua_State* L)
        {
            static const luaL_Reg fns[] = {
                { "print", L_print },
                { "AddEventHandler", L_AddEventHandler },
                { "RemoveEventHandler", L_RemoveEventHandler },
                { "RegisterNetEvent", L_RegisterNetEvent },
                { "RegisterServerEvent", L_RegisterNetEvent },
                { "TriggerEvent", L_TriggerEvent },
                { "CancelEvent", L_CancelEvent },
                { "WasEventCanceled", L_WasEventCanceled },
                { "SetHitDamage", L_SetHitDamage },
                { "TriggerClientEvent", L_TriggerClientEvent },
                { "TriggerLatentClientEvent", L_TriggerClientEvent },
                { "RegisterCommand", L_RegisterCommand },
                { "ExecuteCommand", L_ExecuteCommand },
                { "GetPlayers", L_GetPlayers },
                { "GetNumPlayerIndices", L_GetNumPlayerIndices },
                { "GetPlayerFromIndex", L_GetPlayerFromIndex },
                { "GetPlayerName", L_GetPlayerName },
                { "GetPlayerIdentifiers", L_GetPlayerIdentifiers },
                { "GetNumPlayerIdentifiers", L_GetNumPlayerIdentifiers },
                { "GetPlayerIdentifier", L_GetPlayerIdentifier },
                { "GetPlayerIdentifierByType", L_GetPlayerIdentifierByType },
                { "GetPlayerEndpoint", L_GetPlayerEndpoint },
                { "GetPlayerPing", L_GetPlayerPing },
                { "GetPlayerPosition", L_GetPlayerPosition },
                { "DropPlayer", L_DropPlayer },
                { "CreateThread", L_CreateThread },
                { "Wait", L_Wait },
                { "SetTimeout", L_SetTimeout },
                { "GetGameTimer", L_GetGameTimer },
                { "GetConvar", L_GetConvar },
                { "GetConvarInt", L_GetConvarInt },
                { "GetCurrentResourceName", L_GetCurrentResourceName },
                { "GetResourcePath", L_GetResourcePath },
                { "GetResourceState", L_GetResourceState },
                { "LoadResourceFile", L_LoadResourceFile },
                { "LoadResourceImage", L_LoadResourceImage },
                { "SaveResourceFile", L_SaveResourceFile },
                { "StartResource", L_StartResource },
                { "StopResource", L_StopResource },
                { nullptr, nullptr },
            };
            lua_pushglobaltable(L);
            luaL_setfuncs(L, fns, 0);
            lua_pop(L, 1);
            // Citizen.CreateThread / Wait / SetTimeout / Trace, as scripts often write them.
            lua_createtable(L, 0, 4);
            lua_pushcfunction(L, L_CreateThread);
            lua_setfield(L, -2, "CreateThread");
            lua_pushcfunction(L, L_Wait);
            lua_setfield(L, -2, "Wait");
            lua_pushcfunction(L, L_SetTimeout);
            lua_setfield(L, -2, "SetTimeout");
            lua_pushcfunction(L, L_print);
            lua_setfield(L, -2, "Trace");
            lua_setglobal(L, "Citizen");
            lua_createtable(L, 0, 2);
            lua_pushcfunction(L, L_json_encode);
            lua_setfield(L, -2, "encode");
            lua_pushcfunction(L, L_json_decode);
            lua_setfield(L, -2, "decode");
            lua_setglobal(L, "json");
            SetSource(L, 0);
        }

        // --- fxmanifest.lua ----------------------------------------------------------------------------
        struct Manifest
        {
            std::map<std::string, std::vector<std::string>> lists;   // "server_script" -> files ...
        };

        int L_manifestEntry(lua_State* L)
        {
            auto* m = static_cast<Manifest*>(lua_touserdata(L, lua_upvalueindex(1)));
            std::string key = lua_tostring(L, lua_upvalueindex(2));
            // server_scripts { ... } and server_script '...' are the same list.
            if (key.size() > 1 && key.back() == 's' && key != "files" && key != "lua54" && key != "games" && key != "dependencies")
                key.pop_back();
            if (key == "dependencie")
                key = "dependency";
            auto& list = m->lists[key];
            for (int i = 1; i <= lua_gettop(L); ++i)
            {
                if (lua_type(L, i) == LUA_TSTRING)
                    list.push_back(lua_tostring(L, i));
                else if (lua_istable(L, i))
                    for (lua_Integer j = 1; lua_rawgeti(L, i, j) == LUA_TSTRING; ++j)
                    {
                        list.push_back(lua_tostring(L, -1));
                        lua_pop(L, 1);
                    }
                lua_settop(L, std::max(lua_gettop(L), i));
            }
            // Returns itself, so "key 'a' 'b'" chains also work.
            lua_pushvalue(L, lua_upvalueindex(3));
            return 1;
        }

        int L_manifestIndex(lua_State* L)   // _G's __index in the manifest: any name is an entry
        {
            auto* m = lua_touserdata(L, lua_upvalueindex(1));
            const char* key = lua_tostring(L, 2);
            if (!key)
                return 0;
            lua_pushlightuserdata(L, m);
            lua_pushstring(L, key);
            lua_pushnil(L);   // placeholder for itself
            lua_pushcclosure(L, L_manifestEntry, 3);
            lua_pushvalue(L, -1);
            lua_setupvalue(L, -2, 3);
            return 1;
        }

        bool ReadFile(const fs::path& p, std::string& data)
        {
            std::ifstream in(p, std::ios::binary);
            if (!in)
                return false;
            data.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            return true;
        }

        bool ReadManifest(const fs::path& dir, Manifest& m, std::string& err)
        {
            fs::path file = dir / "fxmanifest.lua";
            std::error_code ec;
            if (!fs::is_regular_file(file, ec))
                file = dir / "__resource.lua";
            std::string code;
            if (!ReadFile(file, code))
            {
                err = "no fxmanifest.lua";
                return false;
            }
            lua_State* L = luaL_newstate();
            luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
            luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
            lua_settop(L, 0);
            lua_pushglobaltable(L);
            lua_createtable(L, 0, 1);
            lua_pushlightuserdata(L, &m);
            lua_pushcclosure(L, L_manifestIndex, 1);
            lua_setfield(L, -2, "__index");
            lua_setmetatable(L, -2);
            lua_pop(L, 1);
            const bool ok = luaL_loadbuffer(L, code.data(), code.size(), "@fxmanifest.lua") == LUA_OK && lua_pcall(L, 0, 0, 0) == LUA_OK;
            if (!ok)
                err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "error";
            lua_close(L);
            return ok;
        }

        // 'server/*.lua': the files of that folder that match (only '*' patterns, in the file name).
        bool Matches(const std::string& pat, const std::string& name)
        {
            size_t p = 0, n = 0, star = std::string::npos, mark = 0;
            while (n < name.size())
            {
                if (p < pat.size() && (pat[p] == '?' || std::tolower(static_cast<unsigned char>(pat[p])) == std::tolower(static_cast<unsigned char>(name[n]))))
                    ++p, ++n;
                else if (p < pat.size() && pat[p] == '*')
                    star = p++, mark = n;
                else if (star != std::string::npos)
                    p = star + 1, n = ++mark;
                else
                    return false;
            }
            while (p < pat.size() && pat[p] == '*')
                ++p;
            return p == pat.size();
        }

        std::vector<fs::path> Expand(const fs::path& dir, const std::string& entry)
        {
            std::vector<fs::path> out;
            if (entry.find('*') == std::string::npos && entry.find('?') == std::string::npos)
            {
                out.push_back(dir / fs::path(std::u8string(entry.begin(), entry.end())));
                return out;
            }
            const fs::path rel(std::u8string(entry.begin(), entry.end()));
            const fs::path folder = dir / rel.parent_path();
            const std::string pat = Utf8(rel.filename());
            std::error_code ec;
            for (const auto& e : fs::directory_iterator(folder, ec))
                if (e.is_regular_file(ec) && Matches(pat, Utf8(e.path().filename())))
                    out.push_back(e.path());
            std::sort(out.begin(), out.end());
            return out;
        }

        void Close(Resource* r)
        {
            g_sleepers.erase(std::remove_if(g_sleepers.begin(), g_sleepers.end(), [&](const Sleeper& s) { return s.res == r; }), g_sleepers.end());
            for (auto it = g_cmds.begin(); it != g_cmds.end();)
                it = it->second.res == r ? g_cmds.erase(it) : std::next(it);
            if (r->L)
                lua_close(r->L);
            r->L = nullptr;
        }

        void StopNow(const std::string& name)
        {
            const auto it = g_res.find(name);
            if (it == g_res.end() || it->second->stopping)
                return;
            Dispatch("onResourceStop", { Value::Of(name) }, 0);
            Dispatch("onServerResourceStop", { Value::Of(name) }, 0);
            if (!it->second->clientFiles.empty() && g_host)
                g_host->ClientResource(name, false);
            it->second->stopping = true;
            Close(it->second.get());
            g_res.erase(name);
            Log("stopped resource " + name);
        }
    }

    // --- Public ------------------------------------------------------------------------------------------
    void Init(Host* host, const fs::path& resourcesDir)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        g_host = host;
        g_dir = resourcesDir;
    }

    void Shutdown()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> names;
        for (auto& [n, r] : g_res)
            names.push_back(n);
        for (auto it = names.rbegin(); it != names.rend(); ++it)
            StopNow(*it);
    }

    std::vector<std::string> Available()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> out;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(g_dir, ec))
            if (e.is_directory(ec) && HasManifest(e.path()))
                out.push_back(Utf8(e.path().filename()));
        std::sort(out.begin(), out.end());
        return out;
    }

    std::vector<std::string> Running()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> out;
        for (auto& [n, r] : g_res)
            out.push_back(n);
        return out;
    }

    bool Start(const std::string& name)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        if (g_res.count(name))
            return true;
        if (name.empty() || name.find_first_of("/\\:") != std::string::npos || name == "." || name == "..")
        {
            Log("cannot start resource \"" + name + "\": not a folder name");
            return false;
        }
        const fs::path dir = ResourceDir(name);
        Manifest m;
        std::string err;
        if (!HasManifest(dir))
        {
            Log("cannot start resource " + name + ": no folder resources\\" + name + " with an fxmanifest.lua");
            return false;
        }
        if (!ReadManifest(dir, m, err))
        {
            Log("cannot start resource " + name + ": fxmanifest.lua: " + err);
            return false;
        }
        for (const std::string& dep : m.lists["dependency"])
            if (dep != name && !Start(dep))
            {
                Log("cannot start resource " + name + ": its dependency " + dep + " did not start");
                return false;
            }
        auto r = std::make_unique<Resource>();
        r->name = name;
        r->dir = dir;
        r->L = luaL_newstate();
        lua_State* L = r->L;
        luaL_openlibs(L);
        lua_pushlightuserdata(L, r.get());
        lua_setfield(L, LUA_REGISTRYINDEX, "vimp.res");
        lua_newtable(L);
        lua_setfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
        Register(L);
        // require() finds modules in the resource's folder.
        lua_getglobal(L, "package");
        const std::string root = Utf8(dir);
        lua_pushstring(L, (root + "/?.lua;" + root + "/?/init.lua").c_str());
        lua_setfield(L, -2, "path");
        lua_pop(L, 1);
        Resource* res = r.get();
        g_res[name] = std::move(r);
        std::vector<std::string> files = m.lists["shared_script"];
        for (const std::string& f : m.lists["server_script"])
            files.push_back(f);
        int loaded = 0, failed = 0;
        for (const std::string& entry : files)
            for (const fs::path& p : Expand(dir, entry))
            {
                std::string code;
                if (!ReadFile(p, code))
                {
                    Log("[" + name + "] cannot read " + Utf8(p.lexically_relative(dir)));
                    ++failed;
                    continue;
                }
                const std::string chunk = "@" + name + "/" + Utf8(p.lexically_relative(dir).generic_u8string());
                if (luaL_loadbuffer(L, code.data(), code.size(), chunk.c_str()) != LUA_OK)
                {
                    Log("[" + name + "] SCRIPT ERROR: " + std::string(lua_tostring(L, -1)));
                    lua_pop(L, 1);
                    ++failed;
                    continue;
                }
                Run(res, L, {}, 0);   // the file's code runs as a thread (it may Wait)
                ++loaded;
            }
        // Its client scripts (shared ones first), sent to the players' games.
        std::vector<std::string> clientEntries = m.lists["shared_script"];
        for (const std::string& f : m.lists["client_script"])
            clientEntries.push_back(f);
        if (!m.lists["client_script"].empty())
            for (const std::string& entry : clientEntries)
                for (const fs::path& p : Expand(dir, entry))
                {
                    std::string code;
                    if (ReadFile(p, code))
                        res->clientFiles.emplace_back(Utf8(p.lexically_relative(dir).generic_u8string()), code);
                    else
                        Log("[" + name + "] cannot read client script " + Utf8(p.lexically_relative(dir)));
                }
        Log("started resource " + name + " (" + std::to_string(loaded) + " script" + (loaded == 1 ? "" : "s") +
            (failed ? ", " + std::to_string(failed) + " not loaded" : "") +
            (res->clientFiles.empty() ? "" : ", " + std::to_string(res->clientFiles.size()) + " for the game") + ")");
        if (!res->clientFiles.empty())
            g_host->ClientResource(name, true);
        Dispatch("onResourceStart", { Value::Of(name) }, 0);
        Dispatch("onServerResourceStart", { Value::Of(name) }, 0);
        return true;
    }

    bool Stop(const std::string& name)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        if (!g_res.count(name))
            return false;
        StopNow(name);
        return true;
    }

    bool Restart(const std::string& name)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        Stop(name);
        return Start(name);
    }

    std::vector<ClientFile> ClientFiles(const std::string& name)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<ClientFile> out;
        for (auto& [n, r] : g_res)
            if ((name.empty() || n == name) && !r->stopping)
                for (const auto& [file, code] : r->clientFiles)
                    out.push_back({ n, file, code });
        return out;
    }

    bool NetEvent(int source, const std::string& name, const std::string& argsJson)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        if (!g_netEvents.count(name))
            return false;
        JsonReader r{ argsJson };
        Value v;
        std::vector<Value> args;
        if (r.Read(v) && v.kind == Value::Tab)
        {
            long long last = 0;   // nulls are left out of the table: the highest index tells how many
            for (const auto& kv : v.tab)
                if (kv.first.kind == Value::Int && kv.first.i > last && kv.first.i <= 64)
                    last = kv.first.i;
            args.resize(static_cast<size_t>(last));
            for (const auto& kv : v.tab)
                if (kv.first.kind == Value::Int && kv.first.i >= 1 && kv.first.i <= last)
                    args[static_cast<size_t>(kv.first.i - 1)] = kv.second;
        }
        Dispatch(name, args, source);
        return true;
    }

    bool PlayerConnecting(int id, const std::string& name, std::string& kick)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        int token = ++g_nextKick;
        g_kicks[token] = "";
        const bool ok = Dispatch("playerConnecting", { Value::Of(name) }, id, PushConnecting, &token);
        kick = g_kicks[token];
        g_kicks.erase(token);
        if (!ok && kick.empty())
            kick = "Refused by the server.";
        return ok && kick.empty();
    }

    void PlayerJoining(int id)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        Dispatch("playerJoining", { Value::Of(std::to_string(id)) }, id);
    }

    void PlayerDropped(int id, const std::string& reason)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        Dispatch("playerDropped", { Value::Of(reason) }, id);
    }

    bool ChatMessage(int id, const std::string& name, const std::string& text)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        return Dispatch("chatMessage", { Value::Of(static_cast<long long>(id)), Value::Of(name), Value::Of(text) }, id);
    }

    int PlayerHit(int attacker, int victim, unsigned weapon, int damage)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        char spec[16];
        snprintf(spec, sizeof spec, "%08X", weapon);
        g_hitDamage.push_back(damage);
        const bool ok = Dispatch("VI-MP:playerHit", { Value::Of(static_cast<long long>(victim)), Value::Of(std::string(spec)),
                                                     Value::Of(static_cast<long long>(damage)) }, attacker);
        const long long out = g_hitDamage.back();
        g_hitDamage.pop_back();
        return ok ? static_cast<int>(out) : 0;
    }

    bool Command(int source, const std::string& line)
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::istringstream in(line);
        std::string name;
        in >> name;
        const auto it = g_cmds.find(Lower(name));
        if (name.empty() || it == g_cmds.end())
            return false;
        if (it->second.restricted && source != 0)
        {
            const std::string denied = "Access denied for command " + name + ".";
            g_host->Chat(source, "*", denied);
            std::string json;
            ToJson(json, Value::Of(denied));
            g_host->ClientEvent(source, "chat:addMessage", "[{\"args\":[" + json + "]}]");   // the in-game chat
            return true;
        }
        Value args;
        args.kind = Value::Tab;
        long long n = 0;
        for (std::string a; in >> a;)
            args.tab.emplace_back(Value::Of(++n), Value::Of(a));
        Resource* r = it->second.res;
        lua_rawgeti(r->L, LUA_REGISTRYINDEX, it->second.ref);
        Run(r, r->L, { Value::Of(static_cast<long long>(source)), args, Value::Of(line) }, source);
        return true;
    }

    std::vector<std::string> Commands()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> out;
        for (auto& [n, c] : g_cmds)
            out.push_back(c.restricted ? n + " (console)" : n);
        return out;
    }

    void Tick()
    {
        std::lock_guard<std::recursive_mutex> l(g_mx);
        std::vector<std::string> stops;
        stops.swap(g_toStop);
        for (const std::string& n : stops)
            StopNow(n);
        const long long now = Now();
        std::vector<Sleeper> due;
        for (auto it = g_sleepers.begin(); it != g_sleepers.end();)
            if (it->wake <= now)
            {
                due.push_back(*it);
                it = g_sleepers.erase(it);
            }
            else
                ++it;
        std::sort(due.begin(), due.end(), [](const Sleeper& a, const Sleeper& b) { return a.wake < b.wake; });
        for (const Sleeper& s : due)
        {
            // Its resource may have stopped meanwhile (an earlier one in this list stopped it).
            const bool alive = std::any_of(g_res.begin(), g_res.end(), [&](auto& kv) { return kv.second.get() == s.res && !kv.second->stopping; });
            if (!alive)
                continue;
            lua_State* L = s.res->L;
            lua_rawgeti(L, LUA_REGISTRYINDEX, s.threadRef);
            luaL_unref(L, LUA_REGISTRYINDEX, s.threadRef);
            lua_State* co = lua_tothread(L, -1);
            Resume(s.res, co, 0, s.source);
        }
    }
}
