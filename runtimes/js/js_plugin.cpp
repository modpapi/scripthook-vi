// ScriptHook VI JavaScript runtime (shvi_js.asi): runs shvi\scripts\*.js and *.mjs with QuickJS-ng (ES2023+).
//
//   const model = GetHashKey('a_f_x_aa_activewear_casual_mixed_low_00');
//   RequestModel(model);
//   const ped = CreatePed(5, model, x, y, z, heading, true, false);
//
// Every native is a global function (CreatePed) and a member of its namespace object (PED.CREATE_PED). A Vector3
// result is [x, y, z]; a Vector3 argument is x, y, z or an [x, y, z] array or an {x, y, z} object; 64-bit values
// are BigInts. Wait(ms) blocks the script; Delay(ms) returns a promise; setTick, setTimeout, setInterval and
// OnKeyDown are there too. A script that has a module's import/export syntax (or the .mjs extension) is an ES module.
#include "script/manager.h"

extern "C" {
#include <quickjs.h>
}

#include <algorithm>
#include <cstring>
#include <set>

namespace shvi::script {
namespace {

struct Timer {
    int id;
    std::int64_t due, every;  // every > 0: repeats
    JSValue fn;
};
struct Sleep {
    std::int64_t due;
    JSValue resolve;
};

struct JsScript {
    Env* env = nullptr;
    std::string name;
    JSRuntime* rt = nullptr;
    JSContext* ctx = nullptr;
    std::filesystem::path dir;
    std::vector<Timer> timers;
    std::vector<Sleep> sleeps;
    std::vector<std::pair<int, JSValue>> ticks;
    std::vector<JSValue> keyDown, keyUp;
    int nextId = 1;
    std::string moduleError;
};

JsScript* Self(JSContext* ctx) { return static_cast<JsScript*>(JS_GetContextOpaque(ctx)); }

// ---------------------------------------------------------------- Value <-> JS
bool ToValue(JSContext* ctx, JSValueConst v, Value& out) {
    if (JS_IsUndefined(v) || JS_IsNull(v)) { out = Value::Nil(); return true; }
    if (JS_IsBool(v)) { out = Value::Bool(JS_ToBool(ctx, v) != 0); return true; }
    if (JS_IsBigInt(v)) {
        std::int64_t n = 0;
        if (JS_ToBigInt64(ctx, &n, v) < 0) return false;
        out = Value::Int(n);
        return true;
    }
    if (JS_IsNumber(v)) {
        if (JS_VALUE_GET_TAG(v) == JS_TAG_INT) { out = Value::Int(JS_VALUE_GET_INT(v)); return true; }
        double d = 0;
        if (JS_ToFloat64(ctx, &d, v) < 0) return false;
        out = Value::Float(d);
        return true;
    }
    if (JS_IsString(v)) {
        size_t n = 0;
        const char* s = JS_ToCStringLen(ctx, &n, v);
        if (!s) return false;
        out = Value::Str(std::string(s, n));
        JS_FreeCString(ctx, s);
        return true;
    }
    if (JS_IsObject(v)) {
        double c[3] = {0, 0, 0};
        bool vec = false;
        if (JS_IsArray(v)) {
            JSValue len = JS_GetPropertyStr(ctx, v, "length");
            std::int32_t n = 0;
            JS_ToInt32(ctx, &n, len);
            JS_FreeValue(ctx, len);
            vec = n == 3;
            for (std::uint32_t k = 0; vec && k < 3; ++k) {
                JSValue e = JS_GetPropertyUint32(ctx, v, k);
                if (!JS_IsNumber(e)) vec = false;
                else JS_ToFloat64(ctx, &c[k], e);
                JS_FreeValue(ctx, e);
            }
        } else {
            static const char* const f[3] = {"x", "y", "z"};
            vec = true;
            for (int k = 0; vec && k < 3; ++k) {
                JSValue e = JS_GetPropertyStr(ctx, v, f[k]);
                if (!JS_IsNumber(e)) vec = false;
                else JS_ToFloat64(ctx, &c[k], e);
                JS_FreeValue(ctx, e);
            }
        }
        out = vec ? Value::Vec(static_cast<float>(c[0]), static_cast<float>(c[1]), static_cast<float>(c[2])) : Value::Nil();
        return true;
    }
    out = Value::Nil();
    return true;
}

JSValue ToJs(JSContext* ctx, const Value& v) {
    switch (v.kind) {
        case Value::Kind::Nil: return JS_UNDEFINED;
        case Value::Kind::Bool: return JS_NewBool(ctx, v.i != 0);
        case Value::Kind::Int:
            if (v.i >= -9007199254740991LL && v.i <= 9007199254740991LL) return JS_NewInt64(ctx, v.i);
            return JS_NewBigInt64(ctx, v.i);
        case Value::Kind::Float: return JS_NewFloat64(ctx, v.f);
        case Value::Kind::Str: return JS_NewStringLen(ctx, v.s.data(), v.s.size());
        case Value::Kind::Vec: {
            JSValue a = JS_NewArray(ctx);
            for (std::uint32_t k = 0; k < 3; ++k) JS_SetPropertyUint32(ctx, a, k, JS_NewFloat64(ctx, v.v[k]));
            return a;
        }
        case Value::Kind::List: {
            JSValue a = JS_NewArray(ctx);
            for (std::uint32_t k = 0; k < v.items.size(); ++k) JS_SetPropertyUint32(ctx, a, k, ToJs(ctx, v.items[k]));
            return a;
        }
    }
    return JS_UNDEFINED;
}

// ---------------------------------------------------------------- calling natives
JSValue CallFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    JsScript* s = Self(ctx);
    const Function& f = s->env->Functions()[static_cast<size_t>(magic)];
    Args args;
    args.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        Value v;
        if (!ToValue(ctx, argv[i], v)) return JS_EXCEPTION;
        args.push_back(std::move(v));
    }
    Args out;
    std::string err;
    if (!s->env->Call(f, args, out, err)) return JS_ThrowTypeError(ctx, "%s", err.c_str());
    if (out.empty()) return JS_UNDEFINED;
    if (out.size() == 1) return ToJs(ctx, out[0]);
    JSValue a = JS_NewArray(ctx);
    for (std::uint32_t k = 0; k < out.size(); ++k) JS_SetPropertyUint32(ctx, a, k, ToJs(ctx, out[k]));
    return a;
}

// ---------------------------------------------------------------- scheduling and console
std::string Stringify(JSContext* ctx, JSValueConst v) {
    const char* c = JS_ToCString(ctx, v);
    std::string s = c ? c : "[object]";
    if (c) JS_FreeCString(ctx, c);
    return s;
}

JSValue JsLog(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int) {
    JsScript* s = Self(ctx);
    std::string line;
    for (int i = 0; i < argc; ++i) {
        if (i) line += ' ';
        line += Stringify(ctx, argv[i]);
    }
    s->env->Log(s->name + ": " + line);
    return JS_UNDEFINED;
}

JSValue JsAddTimer(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int repeat) {
    JsScript* s = Self(ctx);
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_ThrowTypeError(ctx, "a function is expected");
    double ms = 0;
    if (argc > 1) JS_ToFloat64(ctx, &ms, argv[1]);
    if (ms < 0) ms = 0;
    Timer t{s->nextId++, s->env->NowMs() + static_cast<std::int64_t>(ms), repeat ? std::max<std::int64_t>(1, static_cast<std::int64_t>(ms)) : 0, JS_DupValue(ctx, argv[0])};
    s->timers.push_back(t);
    return JS_NewInt32(ctx, t.id);
}

JSValue JsClearTimer(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int) {
    JsScript* s = Self(ctx);
    std::int32_t id = 0;
    if (argc < 1 || JS_ToInt32(ctx, &id, argv[0]) < 0) return JS_UNDEFINED;
    for (auto it = s->timers.begin(); it != s->timers.end(); ++it)
        if (it->id == id) { JS_FreeValue(ctx, it->fn); s->timers.erase(it); break; }
    for (auto it = s->ticks.begin(); it != s->ticks.end(); ++it)
        if (it->first == id) { JS_FreeValue(ctx, it->second); s->ticks.erase(it); break; }
    return JS_UNDEFINED;
}

JSValue JsSetTick(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int) {
    JsScript* s = Self(ctx);
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_ThrowTypeError(ctx, "a function is expected");
    int id = s->nextId++;
    s->ticks.emplace_back(id, JS_DupValue(ctx, argv[0]));
    return JS_NewInt32(ctx, id);
}

JSValue JsDelay(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int) {
    JsScript* s = Self(ctx);
    double ms = 0;
    if (argc > 0) JS_ToFloat64(ctx, &ms, argv[0]);
    JSValue fns[2];
    JSValue promise = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(promise)) return promise;
    JS_FreeValue(ctx, fns[1]);
    s->sleeps.push_back(Sleep{s->env->NowMs() + static_cast<std::int64_t>(ms < 0 ? 0 : ms), fns[0]});
    return promise;
}

JSValue JsOnKey(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int down) {
    JsScript* s = Self(ctx);
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_ThrowTypeError(ctx, "a function is expected");
    (down ? s->keyDown : s->keyUp).push_back(JS_DupValue(ctx, argv[0]));
    return JS_UNDEFINED;
}

JSModuleDef* LoadModule(JSContext* ctx, const char* name, void*) {
    std::string src;
    if (!ReadTextFile(name, src)) {
        JS_ThrowReferenceError(ctx, "could not load module '%s'", name);
        return nullptr;
    }
    JSValue v = JS_Eval(ctx, src.data(), src.size(), name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(v)) return nullptr;
    JSModuleDef* m = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(v));
    JS_FreeValue(ctx, v);
    return m;
}

// ---------------------------------------------------------------- the engine
class JsEngine final : public ScriptEngine {
public:
    JsEngine(Env& env, std::filesystem::path) : env_(env) {}

    void Run(const std::filesystem::path& path, const std::atomic<bool>& stop) override {
        JsScript s;
        s.env = &env_;
        s.name = path.filename().string();
        s.dir = path.parent_path();
        s.rt = JS_NewRuntime();
        if (!s.rt) { env_.Log(s.name + ": out of memory"); return; }
        JS_SetMaxStackSize(s.rt, 512 * 1024);  // the script's fiber has 1 MiB
        s.ctx = JS_NewContext(s.rt);
        JS_SetContextOpaque(s.ctx, &s);
        JS_SetModuleLoaderFunc(s.rt, nullptr, LoadModule, nullptr);
        Install(s);

        std::string source;
        if (!ReadTextFile(path, source)) { env_.Log(s.name + ": cannot read the script"); Free(s); return; }
        const bool module = path.extension() == ".mjs" || JS_DetectModule(source.c_str(), source.size());
        const std::string file = path.generic_string();
        JSValue r = JS_Eval(s.ctx, source.c_str(), source.size(), file.c_str(), module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_ASYNC);  // classic scripts may use top-level await
        if (JS_IsException(r)) Report(s);
        JSValue main = JS_UNDEFINED;  // a module's evaluation promise (top-level await keeps it pending across frames)
        if (!JS_IsException(r) && JS_IsPromise(r)) main = JS_DupValue(s.ctx, r);
        JS_FreeValue(s.ctx, r);

        std::uint64_t cursor = env_.KeyCursor();
        while (!stop) {
            Drain(s);
            if (!s.keyDown.empty() || !s.keyUp.empty()) Keys(s, cursor);
            Timers(s);
            Ticks(s);
            Drain(s);
            if (!JS_IsUndefined(main) && JS_PromiseState(s.ctx, main) != JS_PROMISE_PENDING) {
                Watch(s, main);
                JS_FreeValue(s.ctx, main);
                main = JS_UNDEFINED;
            }
            if (JS_IsUndefined(main) && s.timers.empty() && s.sleeps.empty() && s.ticks.empty() && s.keyDown.empty() && s.keyUp.empty() && !JS_IsJobPending(s.rt)) break;
            env_.api->script_wait(0);
        }
        JS_FreeValue(s.ctx, main);
        Free(s);
    }

private:
    void Watch(JsScript& s, JSValueConst promise) {
        if (JS_PromiseState(s.ctx, promise) == JS_PROMISE_REJECTED) {
            JSValue e = JS_PromiseResult(s.ctx, promise);
            env_.Log(s.name + ": " + Stringify(s.ctx, e));
            JS_FreeValue(s.ctx, e);
        }
    }

    void Report(JsScript& s) {
        JSValue e = JS_GetException(s.ctx);
        std::string msg = Stringify(s.ctx, e);
        JSValue st = JS_GetPropertyStr(s.ctx, e, "stack");
        if (!JS_IsUndefined(st)) msg += "\n" + Stringify(s.ctx, st);
        JS_FreeValue(s.ctx, st);
        JS_FreeValue(s.ctx, e);
        env_.Log(s.name + ": " + msg);
    }

    void Free(JsScript& s) {
        for (auto& t : s.timers) JS_FreeValue(s.ctx, t.fn);
        for (auto& t : s.sleeps) JS_FreeValue(s.ctx, t.resolve);
        for (auto& t : s.ticks) JS_FreeValue(s.ctx, t.second);
        for (auto& f : s.keyDown) JS_FreeValue(s.ctx, f);
        for (auto& f : s.keyUp) JS_FreeValue(s.ctx, f);
        s.timers.clear(); s.sleeps.clear(); s.ticks.clear(); s.keyDown.clear(); s.keyUp.clear();
        JS_FreeContext(s.ctx);
        JS_FreeRuntime(s.rt);
        s.ctx = nullptr;
    }

    void Drain(JsScript& s) {
        JSContext* c = nullptr;
        for (;;) {
            int r = JS_ExecutePendingJob(s.rt, &c);
            if (r == 0) break;
            if (r < 0) Report(s);
        }
    }

    void CallFn(JsScript& s, JSValueConst fn, int argc, JSValueConst* argv) {
        JSValue r = JS_Call(s.ctx, fn, JS_UNDEFINED, argc, argv);
        if (JS_IsException(r)) Report(s);
        JS_FreeValue(s.ctx, r);
    }

    void Timers(JsScript& s) {
        const std::int64_t now = env_.NowMs();
        for (auto it = s.sleeps.begin(); it != s.sleeps.end();) {
            if (it->due > now) { ++it; continue; }
            Sleep sl = *it;
            it = s.sleeps.erase(it);
            JSValue undef = JS_UNDEFINED;
            CallFn(s, sl.resolve, 1, &undef);
            JS_FreeValue(s.ctx, sl.resolve);
        }
        for (size_t i = 0; i < s.timers.size();) {  // a callback may add or clear timers
            if (s.timers[i].due > now) { ++i; continue; }
            Timer t = s.timers[i];
            if (t.every > 0) { s.timers[i].due = now + t.every; ++i; }
            else s.timers.erase(s.timers.begin() + static_cast<std::ptrdiff_t>(i));
            JSValue fn = JS_DupValue(s.ctx, t.fn);
            CallFn(s, fn, 0, nullptr);
            JS_FreeValue(s.ctx, fn);
            if (t.every == 0) JS_FreeValue(s.ctx, t.fn);
        }
    }

    void Ticks(JsScript& s) {
        std::vector<JSValue> fns;
        for (auto& t : s.ticks) fns.push_back(JS_DupValue(s.ctx, t.second));
        for (JSValue& f : fns) {
            CallFn(s, f, 0, nullptr);
            JS_FreeValue(s.ctx, f);
        }
    }

    void Keys(JsScript& s, std::uint64_t& cursor) {
        for (const KeyEvent& e : env_.KeysSince(cursor)) {
            std::vector<JSValue> fns;
            for (JSValue& f : e.down ? s.keyDown : s.keyUp) fns.push_back(JS_DupValue(s.ctx, f));
            for (JSValue& f : fns) {
                JSValue vk = JS_NewInt32(s.ctx, static_cast<std::int32_t>(e.vk));
                CallFn(s, f, 1, &vk);
                JS_FreeValue(s.ctx, vk);
                JS_FreeValue(s.ctx, f);
            }
        }
    }

    void Install(JsScript& s) {
        JSContext* ctx = s.ctx;
        JSValue global = JS_GetGlobalObject(ctx);
        auto def = [&](const char* name, JSCFunctionMagic* fn, int len, int magic) {
            JS_SetPropertyStr(ctx, global, name, JS_NewCFunctionMagic(ctx, fn, name, len, JS_CFUNC_generic_magic, magic));
        };
        def("print", JsLog, 1, 0);
        def("setTimeout", JsAddTimer, 2, 0);
        def("setInterval", JsAddTimer, 2, 1);
        def("clearTimeout", JsClearTimer, 1, 0);
        def("clearInterval", JsClearTimer, 1, 0);
        def("setTick", JsSetTick, 1, 0);
        def("clearTick", JsClearTimer, 1, 0);
        def("Delay", JsDelay, 1, 0);
        def("OnKeyDown", JsOnKey, 1, 1);
        def("OnKeyUp", JsOnKey, 1, 0);
        JSValue console = JS_NewObject(ctx);
        for (const char* n : {"log", "info", "warn", "error", "debug"})
            JS_SetPropertyStr(ctx, console, n, JS_NewCFunctionMagic(ctx, JsLog, n, 1, JS_CFUNC_generic_magic, 0));
        JS_SetPropertyStr(ctx, global, "console", console);

        // Natives: a global per function, and PED.CREATE_PED / PED.CreatePed on the namespace objects.
        const std::vector<Function>& fns = env_.Functions();
        std::set<std::string> seen;
        for (size_t i = 0; i < fns.size(); ++i) {
            const Function& f = fns[i];
            JSValue fn = JS_NewCFunctionMagic(ctx, CallFunction, f.name.c_str(), 0, JS_CFUNC_generic_magic, static_cast<int>(i));
            if (!(f.sig && f.shadowed)) JS_SetPropertyStr(ctx, global, f.name.c_str(), JS_DupValue(ctx, fn));
            if (f.sig && !f.ns.empty()) {
                JSValue ns = JS_GetPropertyStr(ctx, global, f.ns.c_str());
                if (!JS_IsObject(ns)) {
                    JS_FreeValue(ctx, ns);
                    ns = JS_NewObject(ctx);
                    JS_SetPropertyStr(ctx, global, f.ns.c_str(), JS_DupValue(ctx, ns));
                }
                JS_SetPropertyStr(ctx, ns, f.upper.c_str(), JS_DupValue(ctx, fn));
                JS_SetPropertyStr(ctx, ns, f.name.c_str(), JS_DupValue(ctx, fn));
                JS_FreeValue(ctx, ns);
            }
            JS_FreeValue(ctx, fn);
        }
        JS_FreeValue(ctx, global);
    }

    Env& env_;
};

Env* g_env = nullptr;
Manager* g_manager = nullptr;

}  // namespace
}  // namespace shvi::script

extern "C" SHVI_PLUGIN_EXPORT int shvi_plugin_load(const shvi_api* api) {
    using namespace shvi::script;
    if (!shvi_api_compatible(api)) return SHVI_E_ABI_MISMATCH;
    g_env = new Env(api, "js");
    ManagerConfig cfg;
    cfg.extensions = {".js", ".mjs"};
    cfg.make = [](Env& e, const std::filesystem::path& dir) -> std::unique_ptr<ScriptEngine> { return std::make_unique<JsEngine>(e, dir); };
    g_manager = new Manager(*g_env, std::move(cfg));
    return g_manager->Start(SHVI_THIS_MODULE);
}

extern "C" SHVI_PLUGIN_EXPORT void shvi_plugin_unload(void) {
    using namespace shvi::script;
    if (g_manager) g_manager->Shutdown();
    g_manager = nullptr;
    g_env = nullptr;
}
