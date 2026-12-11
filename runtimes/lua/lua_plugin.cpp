// ScriptHook VI Lua runtime (shvi_lua.asi): runs shvi\scripts\*.lua with Lua 5.5.
//
//   local model = joaat("a_f_x_aa_activewear_casual_mixed_low_00")
//   RequestModel(model)
//   local ped = CreatePed(5, model, x, y, z, heading, true, false)
//
// Every native is a global function (CreatePed, CREATE_PED) and a field of its namespace table (PED.CREATE_PED).
// A script is a coroutine scheduler: Wait(ms) yields, CreateThread(fn) starts another coroutine, OnKeyDown(fn)
// registers a key handler. print() goes to shvi.log. docs/SCRIPTING.md has the full reference.
#include "script/manager.h"

// Lua is built as C++ (cmake/script.cmake): errors unwind like exceptions and destructors run.
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <cstring>
#include <set>

namespace shvi::script {
namespace {

struct Thread {
    lua_State* co = nullptr;
    int ref = LUA_NOREF;  // keeps the coroutine alive
    std::int64_t wake = 0;
    bool dead = false;
};

// One per script: the state, its coroutines and key handlers. Reached from a lua_State through the registry.
struct Script {
    Env* env = nullptr;
    std::string name;
    lua_State* L = nullptr;
    std::vector<Thread> threads;
    int keyDown = LUA_NOREF, keyUp = LUA_NOREF;
    std::vector<int> keyDownFns, keyUpFns;
    const std::atomic<bool>* stop = nullptr;
};
const char kScriptKey = 0;

Script* Self(lua_State* L) {
    lua_rawgetp(L, LUA_REGISTRYINDEX, &kScriptKey);
    Script* s = static_cast<Script*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return s;
}

// ---------------------------------------------------------------- Value <-> Lua
bool IsVecTable(lua_State* L, int idx) {
    if (!lua_istable(L, idx)) return false;
    lua_getfield(L, idx, "x");
    lua_getfield(L, idx, "y");
    lua_getfield(L, idx, "z");
    bool ok = lua_isnumber(L, -3) && lua_isnumber(L, -2) && lua_isnumber(L, -1);
    lua_pop(L, 3);
    return ok;
}

Value ToValue(lua_State* L, int idx) {
    switch (lua_type(L, idx)) {
        case LUA_TBOOLEAN: return Value::Bool(lua_toboolean(L, idx) != 0);
        case LUA_TNUMBER: return lua_isinteger(L, idx) ? Value::Int(lua_tointeger(L, idx)) : Value::Float(lua_tonumber(L, idx));
        case LUA_TSTRING: {
            size_t n = 0;
            const char* s = lua_tolstring(L, idx, &n);
            return Value::Str(std::string(s, n));
        }
        case LUA_TTABLE:
            if (IsVecTable(L, idx)) {
                float c[3];
                const char* f[3] = {"x", "y", "z"};
                for (int k = 0; k < 3; ++k) {
                    lua_getfield(L, idx, f[k]);
                    c[k] = static_cast<float>(lua_tonumber(L, -1));
                    lua_pop(L, 1);
                }
                return Value::Vec(c[0], c[1], c[2]);
            }
            return Value::Nil();
        default: return Value::Nil();
    }
}

void PushVec(lua_State* L, float x, float y, float z);

int Push(lua_State* L, const Value& v) {  // returns how many values it pushed
    switch (v.kind) {
        case Value::Kind::Nil: lua_pushnil(L); return 1;
        case Value::Kind::Bool: lua_pushboolean(L, v.i != 0); return 1;
        case Value::Kind::Int: lua_pushinteger(L, static_cast<lua_Integer>(v.i)); return 1;
        case Value::Kind::Float: lua_pushnumber(L, v.f); return 1;
        case Value::Kind::Str: lua_pushlstring(L, v.s.data(), v.s.size()); return 1;
        case Value::Kind::Vec:  // a Vector3 result is three results: local x, y, z = GetEntityCoords(ped, true)
            lua_pushnumber(L, v.v[0]);
            lua_pushnumber(L, v.v[1]);
            lua_pushnumber(L, v.v[2]);
            return 3;
        case Value::Kind::List:
            lua_createtable(L, static_cast<int>(v.items.size()), 0);
            for (size_t k = 0; k < v.items.size(); ++k) {
                Push(L, v.items[k]);  // a Vec inside a list is its first value; lists hold handles
                lua_rawseti(L, -2, static_cast<lua_Integer>(k + 1));
            }
            return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- calling natives
int CallFunction(lua_State* L) {
    Script* s = Self(L);
    const Function* f = static_cast<const Function*>(lua_touserdata(L, lua_upvalueindex(1)));
    const int n = lua_gettop(L);
    int pushed = 0;
    {
        Args args;
        args.reserve(static_cast<size_t>(n));
        for (int i = 1; i <= n; ++i) args.push_back(ToValue(L, i));
        Args out;
        std::string err;
        if (!s->env->Call(*f, args, out, err)) {
            lua_pushlstring(L, err.data(), err.size());
        } else {
            lua_settop(L, 0);
            for (const Value& v : out) pushed += Push(L, v);
            return pushed;
        }
    }
    return lua_error(L);
}

void PushFunction(lua_State* L, const Function* f) {
    lua_pushlightuserdata(L, const_cast<Function*>(f));
    lua_pushcclosure(L, CallFunction, 1);
}

// _G.__index: a name the script uses that is not defined yet resolves to a function and is cached.
int GlobalIndex(lua_State* L) {
    Script* s = Self(L);
    if (lua_type(L, 2) != LUA_TSTRING) return 0;
    const Function* f = s->env->Find(lua_tostring(L, 2));
    if (!f || (f->sig && f->shadowed)) return 0;
    if (std::strchr(lua_tostring(L, 2), '.')) return 0;
    PushFunction(L, f);
    lua_pushvalue(L, -1);
    lua_setglobal(L, lua_tostring(L, 2));  // cache under the spelling the script used
    return 1;
}

// NAMESPACE.NAME: one table per namespace, filled on first use.
int NamespaceIndex(lua_State* L) {
    Script* s = Self(L);
    const char* ns = lua_tostring(L, lua_upvalueindex(1));
    if (lua_type(L, 2) != LUA_TSTRING) return 0;
    const Function* f = s->env->Find(lua_tostring(L, 2));
    if (!f || !f->sig || std::strcmp(f->sig->ns, ns) != 0) {
        // The spelling can belong to another native with the same key: search this namespace.
        f = nullptr;
        std::string key = NameKey(lua_tostring(L, 2));
        for (const Function& g : s->env->Functions())
            if (g.sig && std::strcmp(g.sig->ns, ns) == 0 && NameKey(g.upper) == key) { f = &g; break; }
        if (!f) return 0;
    }
    PushFunction(L, f);
    lua_pushvalue(L, -1);
    lua_setfield(L, 1, lua_tostring(L, 2));
    return 1;
}

// ---------------------------------------------------------------- vec3
void PushVec(lua_State* L, float x, float y, float z) {
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, x); lua_setfield(L, -2, "x");
    lua_pushnumber(L, y); lua_setfield(L, -2, "y");
    lua_pushnumber(L, z); lua_setfield(L, -2, "z");
    luaL_setmetatable(L, "shvi.vec3");
}
int LVec3(lua_State* L) {
    PushVec(L, static_cast<float>(luaL_optnumber(L, 1, 0)), static_cast<float>(luaL_optnumber(L, 2, 0)), static_cast<float>(luaL_optnumber(L, 3, 0)));
    return 1;
}
double Field(lua_State* L, int i, const char* k) {
    lua_getfield(L, i, k);
    double v = lua_tonumber(L, -1);
    lua_pop(L, 1);
    return v;
}
int VecAdd(lua_State* L) { PushVec(L, (float)(Field(L, 1, "x") + Field(L, 2, "x")), (float)(Field(L, 1, "y") + Field(L, 2, "y")), (float)(Field(L, 1, "z") + Field(L, 2, "z"))); return 1; }
int VecSub(lua_State* L) { PushVec(L, (float)(Field(L, 1, "x") - Field(L, 2, "x")), (float)(Field(L, 1, "y") - Field(L, 2, "y")), (float)(Field(L, 1, "z") - Field(L, 2, "z"))); return 1; }
int VecMul(lua_State* L) {
    if (lua_isnumber(L, 1)) { double k = lua_tonumber(L, 1); PushVec(L, (float)(k * Field(L, 2, "x")), (float)(k * Field(L, 2, "y")), (float)(k * Field(L, 2, "z"))); }
    else { double k = luaL_checknumber(L, 2); PushVec(L, (float)(k * Field(L, 1, "x")), (float)(k * Field(L, 1, "y")), (float)(k * Field(L, 1, "z"))); }
    return 1;
}
int VecToString(lua_State* L) { lua_pushfstring(L, "vec3(%f, %f, %f)", Field(L, 1, "x"), Field(L, 1, "y"), Field(L, 1, "z")); return 1; }
int VecUnpack(lua_State* L) { lua_pushnumber(L, Field(L, 1, "x")); lua_pushnumber(L, Field(L, 1, "y")); lua_pushnumber(L, Field(L, 1, "z")); return 3; }

// ---------------------------------------------------------------- scheduling
int LWait(lua_State* L) {
    Script* s = Self(L);
    lua_Integer ms = luaL_optinteger(L, 1, 0);
    if (lua_isyieldable(L)) {
        lua_pushinteger(L, ms < 0 ? 0 : ms);
        return lua_yield(L, 1);
    }
    s->env->api->script_wait(static_cast<std::uint32_t>(ms < 0 ? 0 : ms));  // not in a coroutine (a metamethod, a sort callback)
    return 0;
}

int LCreateThread(lua_State* L) {
    Script* s = Self(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    Thread t;
    t.co = lua_newthread(L);
    t.ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_pushvalue(L, 1);
    lua_xmove(L, t.co, 1);
    t.wake = 0;
    s->threads.push_back(t);
    return 0;
}

int LOnKey(lua_State* L, bool down) {
    Script* s = Self(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    (down ? s->keyDownFns : s->keyUpFns).push_back(luaL_ref(L, LUA_REGISTRYINDEX));
    return 0;
}
int LOnKeyDown(lua_State* L) { return LOnKey(L, true); }
int LOnKeyUp(lua_State* L) { return LOnKey(L, false); }

int LPrint(lua_State* L) {
    Script* s = Self(L);
    std::string line;
    const int n = lua_gettop(L);
    for (int i = 1; i <= n; ++i) {
        size_t len = 0;
        const char* t = luaL_tolstring(L, i, &len);
        if (i > 1) line += '\t';
        line.append(t, len);
        lua_pop(L, 1);
    }
    s->env->Log(s->name + ": " + line);
    return 0;
}

int LTraceback(lua_State* L) {
    const char* msg = lua_tostring(L, 1);
    luaL_traceback(L, L, msg ? msg : "error", 1);
    return 1;
}

// ---------------------------------------------------------------- the engine
class LuaEngine final : public ScriptEngine {
public:
    LuaEngine(Env& env, std::filesystem::path scriptsDir) : env_(env), scripts_(std::move(scriptsDir)) {}

    void Run(const std::filesystem::path& path, const std::atomic<bool>& stop) override {
        Script s;
        s.env = &env_;
        s.name = path.filename().string();
        s.stop = &stop;
        s.L = luaL_newstate();
        lua_State* L = s.L;
        struct Close { lua_State* L; ~Close() { lua_close(L); } } closer{L};
        lua_pushlightuserdata(L, &s);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &kScriptKey);
        luaL_openlibs(L);
        Sandbox(L, path);
        Install(L);

        std::string source;
        if (!ReadTextFile(path, source)) { env_.Log(s.name + ": cannot read the script"); return; }
        const std::string chunk = "@" + path.filename().string();
        if (luaL_loadbuffer(L, source.data(), source.size(), chunk.c_str()) != LUA_OK) {
            env_.Log(s.name + ": " + lua_tostring(L, -1));
            return;
        }
        // The main chunk is the first coroutine.
        Thread main;
        main.co = lua_newthread(L);
        main.ref = luaL_ref(L, LUA_REGISTRYINDEX);
        lua_xmove(L, main.co, 1);
        s.threads.push_back(main);

        std::uint64_t cursor = env_.KeyCursor();
        {
            while (!stop) {
                if (!s.keyDownFns.empty() || !s.keyUpFns.empty()) DispatchKeys(s, cursor);
                const std::int64_t now = env_.NowMs();
                for (size_t i = 0; i < s.threads.size(); ++i) {  // CreateThread may append while we walk
                    Thread& t = s.threads[i];
                    if (t.dead || t.wake > now) continue;
                    Resume(s, i);
                }
                s.threads.erase(std::remove_if(s.threads.begin(), s.threads.end(), [&](Thread& t) {
                    if (!t.dead) return false;
                    luaL_unref(L, LUA_REGISTRYINDEX, t.ref);
                    return true;
                }), s.threads.end());
                if (s.threads.empty() && s.keyDownFns.empty() && s.keyUpFns.empty()) return;  // nothing left to run
                env_.api->script_wait(0);
            }
        }
    }

private:
    void Sandbox(lua_State* L, const std::filesystem::path& path) {
        // A mod script is trusted as much as a plugin, but process spawning and native library loading are not what
        // game scripts are for; leave them out.
        luaL_dostring(L, "os.execute = nil; io.popen = nil; package.loadlib = nil; package.cpath = ''");
        std::string base = scripts_.generic_string();
        std::string own = path.parent_path().generic_string();
        std::string p = own + "/?.lua;" + own + "/?/init.lua;" + base + "/?.lua;" + base + "/?/init.lua;" + base + "/lib/?.lua";
        lua_getglobal(L, "package");
        lua_pushstring(L, p.c_str());
        lua_setfield(L, -2, "path");
        lua_pop(L, 1);
    }

    void Install(lua_State* L) {
        // _G fallback: every native, by any spelling.
        lua_pushglobaltable(L);
        lua_createtable(L, 0, 1);
        lua_pushcfunction(L, GlobalIndex);
        lua_setfield(L, -2, "__index");
        lua_setmetatable(L, -2);
        lua_pop(L, 1);

        static const luaL_Reg funcs[] = {{"Wait", LWait}, {"CreateThread", LCreateThread}, {"OnKeyDown", LOnKeyDown}, {"OnKeyUp", LOnKeyUp},
                                         {"print", LPrint}, {"vec3", LVec3}, {nullptr, nullptr}};
        lua_pushglobaltable(L);
        luaL_setfuncs(L, funcs, 0);
        lua_pop(L, 1);
        lua_pushcfunction(L, LVec3);
        lua_setglobal(L, "vector3");

        luaL_newmetatable(L, "shvi.vec3");
        static const luaL_Reg vm[] = {{"__add", VecAdd}, {"__sub", VecSub}, {"__mul", VecMul}, {"__tostring", VecToString}, {nullptr, nullptr}};
        luaL_setfuncs(L, vm, 0);
        lua_pushcfunction(L, VecUnpack);
        lua_setfield(L, -2, "unpack");
        lua_pushvalue(L, -1);
        lua_setfield(L, -2, "__index");
        lua_pop(L, 1);

        // One table per namespace: PED.CREATE_PED(...).
        std::set<std::string> done;
        for (const Function& f : env_.Functions()) {
            if (!f.sig || f.ns.empty() || !done.insert(f.ns).second) continue;
            lua_createtable(L, 0, 0);
            lua_createtable(L, 0, 1);
            lua_pushstring(L, f.ns.c_str());
            lua_pushcclosure(L, NamespaceIndex, 1);
            lua_setfield(L, -2, "__index");
            lua_setmetatable(L, -2);
            lua_setglobal(L, f.ns.c_str());
        }
    }

    void Report(Script& s, lua_State* co, const char* what) {
        luaL_traceback(s.L, co, what, 0);
        env_.Log(s.name + ": " + lua_tostring(s.L, -1));
        lua_pop(s.L, 1);
    }

    void Resume(Script& s, size_t index) {
        lua_State* co = s.threads[index].co;  // the vector can grow while the coroutine runs (CreateThread)
        int nres = 0;
        int status = lua_resume(co, s.L, 0, &nres);
        if (status == LUA_YIELD) {
            lua_Integer ms = nres > 0 ? lua_tointeger(co, -nres) : 0;
            lua_pop(co, nres);
            s.threads[index].wake = env_.NowMs() + (ms > 0 ? ms : 0);
            if (ms <= 0) s.threads[index].wake = 0;
        } else if (status == LUA_OK) {
            s.threads[index].dead = true;
        } else {
            Report(s, co, lua_tostring(co, -1));
            s.threads[index].dead = true;  // an error ends this coroutine, not the script
        }
    }

    void DispatchKeys(Script& s, std::uint64_t& cursor) {
        for (const KeyEvent& e : env_.KeysSince(cursor)) {
            for (int ref : e.down ? s.keyDownFns : s.keyUpFns) {
                lua_State* L = s.L;
                lua_pushcfunction(L, LTraceback);
                lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
                lua_pushinteger(L, e.vk);
                if (lua_pcall(L, 1, 0, -3) != LUA_OK) {
                    env_.Log(s.name + ": " + lua_tostring(L, -1));
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);
            }
        }
    }

    Env& env_;
    std::filesystem::path scripts_;
};

Env* g_env = nullptr;
Manager* g_manager = nullptr;

}  // namespace
}  // namespace shvi::script

extern "C" SHVI_PLUGIN_EXPORT int shvi_plugin_load(const shvi_api* api) {
    using namespace shvi::script;
    if (!shvi_api_compatible(api)) return SHVI_E_ABI_MISMATCH;
    g_env = new Env(api, "lua");
    ManagerConfig cfg;
    cfg.extensions = {".lua"};
    cfg.make = [](Env& e, const std::filesystem::path& dir) -> std::unique_ptr<ScriptEngine> { return std::make_unique<LuaEngine>(e, dir); };
    g_manager = new Manager(*g_env, std::move(cfg));
    return g_manager->Start(SHVI_THIS_MODULE);
}

extern "C" SHVI_PLUGIN_EXPORT void shvi_plugin_unload(void) {
    using namespace shvi::script;
    if (g_manager) g_manager->Shutdown();
    // Script fibers are freed where they wait, without unwinding: leak the manager and environment on purpose.
    g_manager = nullptr;
    g_env = nullptr;
}
