// ScriptHook VI .NET runtime (shvi_dotnet.asi): hosts the .NET runtime (hostfxr) and runs the class libraries in
// shvi\scripts as scripts, written against ScriptHookVI.Net (runtimes/dotnet/ScriptHookVI.Net).
//
//   public class MyScript : Script {
//       public MyScript() { Tick += (s, e) => { ... }; }
//   }
//
// Natives only work on the game's script thread, but a .NET script wants a thread of its own to Wait on. So every script
// thread posts its requests (a native call, a Wait, a spawn) to its script fiber, which runs them here and replies:
// one thing runs at a time, as in ScriptHookVDotNet. The managed side is ScriptHookVI.Net.dll next to this plugin's
// shvi\dotnet folder (SHVI_DOTNET overrides it).
#include "script/env.h"
#include "script/guard.h"
#include "script/manager.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <thread>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

namespace fs = std::filesystem;

namespace shvi::script {
namespace {

using char_t = fs::path::value_type;

// ---------------------------------------------------------------- the wire protocol (ScriptHookVI.Net/Native.cs)
enum Op : std::int32_t {
    OpNative = 1, OpWait = 2, OpNativeExists = 3, OpNoteModel = 4, OpResolveModel = 5, OpSpawnPed = 6, OpSpawnVehicle = 7, OpSpawnObject = 8,
    OpWorldGetAll = 9, OpPollKeys = 10, OpKeyIsDown = 11, OpNotify = 12, OpHelpShow = 13, OpHelpClear = 14, OpSubtitle = 15, OpNowMs = 16,
    OpGameInfo = 17, OpLog = 18,
    OpGameImage = 19, OpGameFind = 20, OpGameCall = 21, OpGameHook = 22, OpGameUnhook = 23,  // ABI 1.14
};

struct NetRequest {
    std::int32_t op;
    std::int32_t n;
    std::uint64_t data[48];
    std::uint64_t ret[16];
};

struct HostTable {
    void (*log)(const char*);
    void (*register_script)(int id, const char* name, NetRequest* req);
};

struct Managed {
    int (*initialize)(HostTable*, const char*, int) = nullptr;
    int (*scan)() = nullptr;
    int (*resume)(int) = nullptr;
    void (*abort)(int) = nullptr;
    void (*shutdown)() = nullptr;
};

// hostfxr (hosting/hostfxr.h)
using hostfxr_handle = void*;
struct hostfxr_initialize_parameters {
    std::size_t size;
    const char_t* host_path;
    const char_t* dotnet_root;
};
using hostfxr_initialize_for_runtime_config_fn = int (*)(const char_t*, const hostfxr_initialize_parameters*, hostfxr_handle*);
using hostfxr_get_runtime_delegate_fn = int (*)(hostfxr_handle, int, void**);
using hostfxr_close_fn = int (*)(hostfxr_handle);
using load_assembly_and_get_function_pointer_fn = int (*)(const char_t*, const char_t*, const char_t*, const char_t*, void*, void**);
constexpr int kLoadAssemblyAndGetFunctionPointer = 5;  // hdt_load_assembly_and_get_function_pointer
const char_t* const kUnmanagedCallersOnly = reinterpret_cast<const char_t*>(static_cast<std::intptr_t>(-1));  // UNMANAGEDCALLERSONLY_METHOD

// Every call into managed code runs on this one thread. The game moves its fibers between OS threads and ends some of them;
// a thread the CLR attached to a game thread that later exits makes the runtime assert ("managed code after the thread state
// was destroyed") and hang the process. A thread of our own lives as long as the runtime, so no game thread ever enters it.
class ClrThread {
public:
    // Runs f on the CLR thread and waits at most `timeout` for it. Returns false if the runtime did not answer in time
    // (a hung or asserting CLR): the thread is then abandoned for good and every later call fails at once, so the game
    // never waits on a dead runtime.
    template <class R, class F>
    bool Run(F f, R* out, std::chrono::milliseconds timeout = std::chrono::seconds(30)) {
        if (dead_) return false;
        struct Box {
            std::mutex m;
            std::condition_variable cv;
            bool done = false;
            R value{};
        };
        auto box = std::make_shared<Box>();
        Post([box, f]() mutable {
            R v = f();
            std::lock_guard<std::mutex> lock(box->m);
            box->value = v;
            box->done = true;
            box->cv.notify_one();
        });
        std::unique_lock<std::mutex> lock(box->m);
        if (!box->cv.wait_for(lock, timeout, [&] { return box->done; })) {
            dead_ = true;
            return false;
        }
        *out = box->value;
        return true;
    }
    bool RunVoid(std::function<void()> f, std::chrono::milliseconds timeout = std::chrono::seconds(30)) {
        int unused = 0;
        return Run<int>([f] { f(); return 0; }, &unused, timeout);
    }
    bool Dead() const { return dead_; }

private:
    void Post(std::function<void()> job) {
        std::lock_guard<std::mutex> lock(m_);
        if (!started_) {
            started_ = true;
            std::thread([this] { Loop(); }).detach();  // lives on purpose: the runtime is never unloaded
        }
        q_.push_back(std::move(job));
        cv_.notify_one();
    }
    void Loop() {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(m_);
                cv_.wait(lock, [&] { return !q_.empty(); });
                job = std::move(q_.front());
                q_.pop_front();
            }
            job();
        }
    }
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> q_;
    bool started_ = false;
    std::atomic<bool> dead_{false};
};

struct Slot;
struct State {
    Env* env = nullptr;
    void* module = nullptr;
    fs::path scripts, dotnetDir;
    bool hotReload = true;
    Managed managed;
    ClrThread clr;
    std::mutex pendingMutex;
    std::vector<Slot*> pending;  // scripts the managed scanner found, to register on the game thread
    bool ready = false, failed = false;
    std::mutex logMutex;
    std::atomic<bool> shutdown{false};
};
State* g = nullptr;

struct Slot {
    int id;
    std::string name;
    NetRequest* req;
    std::vector<void*> hooks;  // game_hook targets this script holds: removed when it ends
};

// A script's detours are code of its (collectible) assembly: its hooks go before the script does.
void DropHooks(Slot& s, const shvi_api* api) {
    if (SHVI_API_HAS(api, game_unhook) && api->game_unhook)
        for (void* target : s.hooks) api->game_unhook(target);
    s.hooks.clear();
}

// ---------------------------------------------------------------- locating hostfxr
void* LoadLib(const fs::path& p) {
#if defined(_WIN32)
    return LoadLibraryW(p.c_str());
#else
    return dlopen(p.c_str(), RTLD_LAZY | RTLD_LOCAL);
#endif
}
void* Sym(void* lib, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name));
#else
    return dlsym(lib, name);
#endif
}

// Numeric version order of "10.0.15", "8.0.34-preview.1": the highest installed hostfxr runs the newest runtime.
bool VersionLess(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& s) {
        std::vector<int> v;
        std::size_t i = 0;
        while (i < s.size()) {
            v.push_back(std::atoi(s.c_str() + i));
            std::size_t d = s.find_first_of(".-", i);
            if (d == std::string::npos || s[d] == '-') break;
            i = d + 1;
        }
        return v;
    };
    return parts(a) < parts(b);
}

std::vector<fs::path> DotnetRoots() {
    std::vector<fs::path> roots;
    if (const char* e = std::getenv("DOTNET_ROOT")) roots.emplace_back(e);
#if defined(_WIN32)
    wchar_t buf[MAX_PATH * 2];
    DWORD n = sizeof(buf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\dotnet\\Setup\\InstalledVersions\\x64", L"InstallLocation", RRF_RT_REG_SZ, nullptr, buf, &n) == ERROR_SUCCESS)
        roots.emplace_back(buf);
    if (const char* pf = std::getenv("ProgramFiles")) roots.emplace_back(fs::path(pf) / "dotnet");
#else
    roots.emplace_back("/usr/share/dotnet");
    roots.emplace_back("/usr/lib/dotnet");
    roots.emplace_back("/usr/local/share/dotnet");
    if (const char* h = std::getenv("HOME")) roots.emplace_back(fs::path(h) / ".dotnet");
#endif
    return roots;
}

bool FindHostfxr(fs::path* fxr, fs::path* root) {
#if defined(_WIN32)
    const char* lib = "hostfxr.dll";
#elif defined(__APPLE__)
    const char* lib = "libhostfxr.dylib";
#else
    const char* lib = "libhostfxr.so";
#endif
    for (const fs::path& r : DotnetRoots()) {
        std::error_code ec;
        fs::path dir = r / "host" / "fxr";
        std::string best;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            std::string v = e.path().filename().string();
            if (fs::exists(e.path() / lib, ec) && (best.empty() || VersionLess(best, v))) best = v;
        }
        if (!best.empty()) {
            *fxr = dir / best / lib;
            *root = r;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- log, callable from any thread
void HostLog(const char* line) {
    if (!g || !g->env) return;
    std::lock_guard<std::mutex> lock(g->logMutex);
    g->env->Log(line);
}

// ---------------------------------------------------------------- serving a request on the game thread
void Serve(Slot& s) {
    NetRequest& r = *s.req;
    Env& env = *g->env;
    const shvi_api* api = env.api;
    std::memset(r.ret, 0, sizeof(r.ret));
    switch (r.op) {
        case OpNative: {
            const std::uint64_t hash = r.data[0];
            if (api->native_exists && !api->native_exists(hash)) {
                static std::mutex m;
                static std::vector<std::uint64_t> warned;
                std::lock_guard<std::mutex> lock(m);
                if (std::find(warned.begin(), warned.end(), hash) == warned.end()) {
                    warned.push_back(hash);
                    char t[96];
                    std::snprintf(t, sizeof(t), "native 0x%016llX is not bound in this game build: it returns zeros", static_cast<unsigned long long>(hash));
                    env.Log(t);
                }
            }
            char nm[32];
            std::snprintf(nm, sizeof(nm), "0x%016llX", static_cast<unsigned long long>(hash));
            NativeScope inNative(nm);
            api->native_init(hash);
            for (int i = 1; i < r.n; ++i) api->native_push64(r.data[i]);
            const std::uint64_t* out = api->native_call();
            std::memcpy(r.ret, out, sizeof(std::uint64_t) * 16 > sizeof(r.ret) ? sizeof(r.ret) : sizeof(std::uint64_t) * 16);
            break;
        }
        case OpWait: api->script_wait(static_cast<std::uint32_t>(r.data[0])); break;
        case OpNativeExists: r.ret[0] = api->native_exists ? api->native_exists(r.data[0]) != 0 : 0; break;
        case OpNoteModel: {
            const char* name = reinterpret_cast<const char*>(r.data[0]);
            r.ret[0] = env.models.Note(name);
            std::uint32_t h = 0;
            for (const char* c = name; *c; ++c) {
                h += static_cast<std::uint8_t>(*c >= 'A' && *c <= 'Z' ? *c + 32 : *c);
                h += h << 10;
                h ^= h >> 6;
            }
            h += h << 3; h ^= h >> 11; h += h << 15;
            r.ret[1] = h;
            break;
        }
        case OpResolveModel: r.ret[0] = env.models.Resolve(r.data[0]); break;
        case OpSpawnPed:
        case OpSpawnVehicle:
        case OpSpawnObject: {
            auto f = [&](int i) { return shvi_u2f(static_cast<std::uint32_t>(r.data[i])); };
            shvi_entity_ref made{};
            std::string err;
            bool ok = r.op == OpSpawnPed       ? SpawnPed(env, r.data[0], f(1), f(2), f(3), f(4), &made, err)
                      : r.op == OpSpawnVehicle ? SpawnVehicle(env, r.data[0], f(1), f(2), f(3), f(4), &made, err)
                                               : SpawnObject(env, r.data[0], f(1), f(2), f(3), &made, err);
            if (!ok) env.Log(err);
            r.ret[0] = made.lo;
            r.ret[1] = made.hi;
            r.ret[2] = ok ? 1 : 0;
            break;
        }
        case OpWorldGetAll: {
            auto* out = reinterpret_cast<shvi_entity_ref*>(r.data[1]);
            int n = SHVI_API_HAS(api, world_get_all) && api->world_get_all ? api->world_get_all(static_cast<std::uint32_t>(r.data[0]), out, static_cast<int>(r.data[2])) : 0;
            r.ret[0] = n < 0 ? 0 : static_cast<std::uint64_t>(n);
            break;
        }
        case OpPollKeys: {
            auto* out = reinterpret_cast<std::uint32_t*>(r.data[0]);
            auto* cursor = reinterpret_cast<std::uint64_t*>(r.data[2]);
            std::uint64_t c = *cursor;
            std::vector<KeyEvent> ev = env.KeysSince(c);
            *cursor = c;
            std::size_t n = std::min<std::size_t>(ev.size(), static_cast<std::size_t>(r.data[1]));
            for (std::size_t i = 0; i < n; ++i) {
                out[i * 2] = ev[i].vk;
                out[i * 2 + 1] = ev[i].down ? 1 : 0;
            }
            r.ret[0] = n;
            break;
        }
        case OpKeyIsDown: r.ret[0] = env.KeyDown(static_cast<std::uint32_t>(r.data[0])) ? 1 : 0; break;
        case OpNotify:
            if (SHVI_API_HAS(api, notify) && api->notify) api->notify(reinterpret_cast<const char*>(r.data[0]), static_cast<std::int32_t>(r.data[1]));
            break;
        case OpHelpShow: {
            std::uint64_t id = 0;
            if (SHVI_API_HAS(api, hud_help_clear) && api->hud_help_show &&
                api->hud_help_show(reinterpret_cast<const char*>(r.data[0]), static_cast<std::int32_t>(r.data[1]), &id) == SHVI_OK)
                r.ret[0] = id;
            break;
        }
        case OpHelpClear:
            if (SHVI_API_HAS(api, hud_help_clear) && api->hud_help_clear) api->hud_help_clear(r.data[0]);
            break;
        case OpSubtitle:
            if (SHVI_API_HAS(api, hud_subtitle_clear) && api->hud_subtitle_show) api->hud_subtitle_show(reinterpret_cast<const char*>(r.data[0]), static_cast<std::int32_t>(r.data[1]));
            break;
        case OpNowMs: r.ret[0] = static_cast<std::uint64_t>(env.NowMs()); break;
        case OpGameInfo: r.ret[0] = api->game_build(); break;
        case OpLog: env.Log(reinterpret_cast<const char*>(r.data[0])); break;
        case OpGameImage: {  // ret[0] = base, ret[1] = size
            std::size_t size = 0;
            if (SHVI_API_HAS(api, game_image) && api->game_image) r.ret[0] = reinterpret_cast<std::uint64_t>(api->game_image(&size));
            r.ret[1] = size;
            break;
        }
        case OpGameFind: {  // data[0] = utf-8 pattern; ret[0] = address, ret[1] = matches
            std::uint32_t matches = 0;
            if (SHVI_API_HAS(api, game_find) && api->game_find)
                r.ret[0] = reinterpret_cast<std::uint64_t>(api->game_find(reinterpret_cast<const char*>(r.data[0]), &matches));
            r.ret[1] = matches;
            break;
        }
        case OpGameCall: {  // data[0] = function, data[1] = flags, data[2..n-1] = arguments; ret[0] = result, ret[1] = status
            int rc = SHVI_E_UNSUPPORTED;
            const int argc = r.n - 2;
            if (argc < 0 || argc > static_cast<int>(SHVI_CALL_MAX_ARGS)) rc = SHVI_E_INVALID_ARG;
            else if (SHVI_API_HAS(api, game_call) && api->game_call)
                rc = api->game_call(reinterpret_cast<void*>(r.data[0]), static_cast<std::uint32_t>(r.data[1]), r.data + 2,
                                    static_cast<std::uint32_t>(argc), &r.ret[0]);
            r.ret[1] = static_cast<std::uint64_t>(static_cast<std::int64_t>(rc));
            break;
        }
        case OpGameHook: {  // data[0] = target, data[1] = detour; ret[0] = original, ret[1] = status
            int rc = SHVI_E_UNSUPPORTED;
            void* original = nullptr;
            if (SHVI_API_HAS(api, game_unhook) && api->game_hook) {
                rc = api->game_hook(SHVI_THIS_MODULE, reinterpret_cast<void*>(r.data[0]), reinterpret_cast<void*>(r.data[1]), &original);
                if (rc == SHVI_OK) s.hooks.push_back(reinterpret_cast<void*>(r.data[0]));
            }
            r.ret[0] = reinterpret_cast<std::uint64_t>(original);
            r.ret[1] = static_cast<std::uint64_t>(static_cast<std::int64_t>(rc));
            break;
        }
        case OpGameUnhook: {  // data[0] = target; ret[1] = status
            int rc = SHVI_E_INVALID_ARG;
            void* target = reinterpret_cast<void*>(r.data[0]);
            if (auto it = std::find(s.hooks.begin(), s.hooks.end(), target); it != s.hooks.end()) {  // only its own
                s.hooks.erase(it);
                rc = SHVI_API_HAS(api, game_unhook) && api->game_unhook ? api->game_unhook(target) : SHVI_E_UNSUPPORTED;
            }
            r.ret[1] = static_cast<std::uint64_t>(static_cast<std::int64_t>(rc));
            break;
        }
        default: break;
    }
}

// ---------------------------------------------------------------- a script's fiber
// The CLR stopped answering (a failed runtime assertion, a deadlock): nothing of .NET can run again in this process.
void RuntimeLost(const char* what) {
    static std::atomic<bool> said{false};
    if (!said.exchange(true))
        g->env->Log(std::string("the .NET runtime stopped answering (") + what + "): .NET scripts are disabled until the game restarts; Lua and JS scripts are not affected");
}

void RunScriptFiber(Slot* s) {
    for (;;) {
        const int id = s->id;
        int st = 1;
        if (g->shutdown) g->clr.RunVoid([id] { g->managed.abort(id); }, std::chrono::seconds(5));
        if (!g->clr.Run<int>([id] { return g->managed.resume(id); }, &st)) {  // the script runs until its next request or its end
            RuntimeLost(s->name.c_str());
            break;
        }
        if (st == 1) break;
        if (st == 2) {
            g->env->Log(s->name + ": did not answer for 10 seconds; the script was dropped");
            g->clr.RunVoid([id] { g->managed.abort(id); }, std::chrono::seconds(5));
            break;
        }
        Serve(*s);
    }
}

void ScriptFiber(void* p) {
    Slot* s = static_cast<Slot*>(p);
    ScriptScope scope("dotnet", s->name);
    Fault fault;
    // A fault while serving a request (a bad pointer in a native) ends this script, not the game.
    const bool ran = GuardedCall([](void* q) { RunScriptFiber(static_cast<Slot*>(q)); }, s, &fault);
    DropHooks(*s, g->env->api);  // however it ended: before its assembly can be unloaded
    if (!ran) {
        g->env->Log(s->name + ": script stopped after a " + Describe(fault) + "; the game and the other scripts go on");
        g->clr.RunVoid([id = s->id] { g->managed.abort(id); }, std::chrono::seconds(5));
    }
}

void RegisterScript(int id, const char* name, NetRequest* req) {
    // Runs on the CLR thread: only note the script; the supervisor registers its fiber on the game thread.
    std::lock_guard<std::mutex> lock(g->pendingMutex);
    g->pending.push_back(new Slot{id, name, req});
}

// ---------------------------------------------------------------- starting the runtime
bool StartRuntime() {
    fs::path fxr, root;
    if (!FindHostfxr(&fxr, &root)) {
        g->env->Log("the .NET runtime is not installed (no hostfxr under DOTNET_ROOT or Program Files\\dotnet); install the .NET 10 runtime from https://dotnet.microsoft.com/download");
        return false;
    }
    fs::path assembly = g->dotnetDir / "ScriptHookVI.Net.dll", config = g->dotnetDir / "ScriptHookVI.Net.runtimeconfig.json";
    std::error_code ec;
    if (!fs::exists(assembly, ec) || !fs::exists(config, ec)) {
        g->env->Log("ScriptHookVI.Net.dll is missing from " + g->dotnetDir.string());
        return false;
    }
    void* lib = LoadLib(fxr);
    auto init = reinterpret_cast<hostfxr_initialize_for_runtime_config_fn>(lib ? Sym(lib, "hostfxr_initialize_for_runtime_config") : nullptr);
    auto getDelegate = reinterpret_cast<hostfxr_get_runtime_delegate_fn>(lib ? Sym(lib, "hostfxr_get_runtime_delegate") : nullptr);
    auto close = reinterpret_cast<hostfxr_close_fn>(lib ? Sym(lib, "hostfxr_close") : nullptr);
    if (!init || !getDelegate || !close) {
        g->env->Log("could not load " + fxr.string());
        return false;
    }
    hostfxr_initialize_parameters params{sizeof(params), nullptr, root.c_str()};
    hostfxr_handle ctx = nullptr;
    int rc = init(config.c_str(), &params, &ctx);
    if (rc < 0 || !ctx) {  // 0x00000001 and 0x00000002 are success codes (runtime already initialised)
        char t[96];
        std::snprintf(t, sizeof(t), "hostfxr_initialize_for_runtime_config failed (0x%08X): is the .NET 10 runtime installed?", static_cast<unsigned>(rc));
        g->env->Log(t);
        if (ctx) close(ctx);
        return false;
    }
    void* fn = nullptr;
    rc = getDelegate(ctx, kLoadAssemblyAndGetFunctionPointer, &fn);
    close(ctx);
    if (rc != 0 || !fn) {
        g->env->Log("the runtime would not give the assembly loader");
        return false;
    }
    auto load = reinterpret_cast<load_assembly_and_get_function_pointer_fn>(fn);
    auto get = [&](const char_t* method, void** out) {
        int r = load(assembly.c_str(), fs::path("ScriptHookVI.Net.Host, ScriptHookVI.Net").c_str(), method, kUnmanagedCallersOnly, nullptr, out);
        return r == 0 && *out;
    };
    Managed& m = g->managed;
    void *a = nullptr, *b = nullptr, *c = nullptr, *d = nullptr, *e = nullptr;
    if (!get(fs::path("Initialize").c_str(), &a) || !get(fs::path("Scan").c_str(), &b) || !get(fs::path("Resume").c_str(), &c) ||
        !get(fs::path("Abort").c_str(), &d) || !get(fs::path("Shutdown").c_str(), &e)) {
        g->env->Log("ScriptHookVI.Net.dll does not have the entry points this plugin needs (version mismatch?)");
        return false;
    }
    m.initialize = reinterpret_cast<int (*)(HostTable*, const char*, int)>(a);
    m.scan = reinterpret_cast<int (*)()>(b);
    m.resume = reinterpret_cast<int (*)(int)>(c);
    m.abort = reinterpret_cast<void (*)(int)>(d);
    m.shutdown = reinterpret_cast<void (*)()>(e);
    static HostTable table{&HostLog, &RegisterScript};
    std::string dir = g->scripts.string();
    if (m.initialize(&table, dir.c_str(), g->hotReload ? 1 : 0) != 0) {
        g->env->Log("ScriptHookVI.Net failed to initialise");
        return false;
    }
    return true;
}

void Supervisor(void*) {
    State& st = *g;
    st.env->Log("scripts in " + st.scripts.string() + (st.hotReload ? " (reload on save)" : ""));
    bool started = false;
    if (!st.clr.Run<bool>([] { return StartRuntime(); }, &started, std::chrono::seconds(60)) || !started) {
        st.failed = true;
        return;
    }
    st.ready = true;
    st.env->Log(".NET runtime started");
    while (!st.shutdown) {
        if (!st.clr.RunVoid([&] { st.managed.scan(); })) {
            RuntimeLost("scan");
            return;
        }
        std::vector<Slot*> fresh;
        {
            std::lock_guard<std::mutex> lock(st.pendingMutex);
            fresh.swap(st.pending);
        }
        for (Slot* slot : fresh) {
            st.env->Log("start " + slot->name);
            st.env->api->script_register(st.module, &ScriptFiber, slot);
        }
        st.env->api->script_wait(1000);
    }
}

}  // namespace
}  // namespace shvi::script

extern "C" SHVI_PLUGIN_EXPORT int shvi_plugin_load(const shvi_api* api) {
    using namespace shvi::script;
    if (!shvi_api_compatible(api)) return SHVI_E_ABI_MISMATCH;
    g = new State();
    g->env = new Env(api, "dotnet");
    g->module = SHVI_THIS_MODULE;
    g->scripts = DefaultScriptsDir(reinterpret_cast<const void*>(&shvi_plugin_load));
    const char* d = std::getenv("SHVI_DOTNET");
    g->dotnetDir = d && *d ? fs::path(d) : ModuleFolder(reinterpret_cast<const void*>(&shvi_plugin_load)).parent_path() / "dotnet";
    std::error_code ec;
    g->hotReload = !fs::exists(g->scripts / "hot_reload.off", ec);
#if defined(_WIN32)
    // The CLR cannot be unloaded: pin this plugin so a hot reload of the plugin folder never frees code the runtime still calls.
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&shvi_plugin_load), &pinned);
#endif
    return api->script_register(SHVI_THIS_MODULE, &Supervisor, nullptr);
}

extern "C" SHVI_PLUGIN_EXPORT void shvi_plugin_unload(void) {
    using namespace shvi::script;
    if (!g) return;
    g->shutdown = true;
    if (g->ready && g->managed.shutdown) g->clr.RunVoid([] { g->managed.shutdown(); }, std::chrono::seconds(5));
    // The runtime and the script fibers stay: leak the state on purpose (see the pin above).
}
