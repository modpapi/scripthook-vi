// ScriptHookVI.dll: wires the generic core to a game profile and exposes the
// C ABI to plugins. Always started on a thread of its own or the host's (never
// under the loader lock).
//
// Game folder layout:
//   <game>\dinput8.dll                 proxy loader (or another proxy, see pick_proxy)
//   <game>\shvi\ScriptHookVI.dll          this
//   <game>\shvi\shvi.log
//   <game>\shvi\crossmap\<build>.txt   optional hash crossmap
//   <game>\shvi\denylist.txt          optional natives plugins may never call
//   <game>\shvi\plugins\*.asi          plugins (C ABI, shvi.h)
//   <game>\shvi\shvi_crash.exe         crash report helper; reports go to shvi\crashes\
//   <game>\shvi\hot_reload.on          optional: plugins load from copies and reload when rebuilt
//   <game>\shvi\console.on             optional: the native console (` key) and call tracer; they write
//                                      shvi\console.log and shvi\trace.log and run shvi\console.run
//
// Runner layout (a runner such as larp maps the game itself): the same files sit next to the
// runner exe, with a proxy it imports (xinput1_4.dll for larp) in place of dinput8.dll.
//
// Mods-folder layout (a layer that loads every DLL in its mods folder: VIctory and its forks,
// darner, larp): only the core sits in the folder the layer scans; its files go one level down,
// where the layer does not look. DllMain starts a thread that waits for the title image.
//   <mods>\ScriptHookVI.dll               this
//   <mods>\shvi\shvi.log, shvi\plugins\*.asi, shvi\natives\, ...   as under <game>\shvi above
//
// Started by: the proxy loader (shvi_core_start), a patched VIctory (victory_on_title_mapped) or
// the mods-folder thread; the first to claim StartOnce wins.
#include "callbacks.h"
#include "console.h"
#include "crash/crash_guard.h"
#include "crossmap.h"
#include "denylist.h"
#include "engine_call.h"
#include "fiber_scheduler.h"
#include "game_profile.h"
#include "host_info.h"
#include "hot_reload.h"
#include "input_block.h"
#include "invoker.h"
#include "log.h"
#include "online_guard.h"
#include "ped_create.h"
#include "title_finder.h"
#include "trace.h"
#include "overlay_d3d12.h"
#include "engine/draw.h"
#include "engine/game_code.h"
#include "engine/notify.h"
#include "shvi/shvi.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace shvi {
void RunBenchmarkPostPhysicsCallback();
// True while the native console is open: the game should not see the keyboard. Hook point for the
// input-block feature (see OnTick).
bool ConsoleWantsInputBlock() { return console::WantsInputBlock(); }
namespace {

// A plugin file in shvi\plugins and the module loaded for it.
struct PluginRecord {
    std::wstring name;          // file name, e.g. trainer.asi
    std::wstring copy;          // the copy it was loaded from (hot reload), else empty
    HMODULE module = nullptr;   // null: not loaded (failed, or skipped)
    int rc = SHVI_E_NOT_READY;  // shvi_plugin_load's result
};

// shvi\hot_reload.on: plugins load from copies and reload when their file changes (ReloadChangedPlugins).
struct HotReload {
    bool on = false;
    std::unique_ptr<reload::ShadowStore> store;
    reload::Watcher watcher;
    std::uint64_t nextScanMs = 0;
    static constexpr std::uint64_t kScanEveryMs = 500;
};

struct Core {
    HostInfo host;
    std::unique_ptr<GameProfile> profile;
    std::unique_ptr<Invoker> invoker;
    FiberScheduler scheduler;
    OnlineGuard guard;
    Crossmap crossmap;
    Denylist denylist;
    CallbackList<> tickCallbacks;              // ABI 1.1 tick_register
    ReadyGate ready;                           // T2.6: game in play + guard
    CallbackList<std::uint32_t, int> keys;     // keyboard_register
    std::atomic<HWND> window{nullptr};
    std::atomic<LONG_PTR> origWndProc{0};
    bool windowAnsi = false;
    std::vector<std::wstring_view> antiCheat;
    std::vector<PluginRecord> plugins;
    HotReload hot;
    std::uint64_t waitHash = 0;
    std::string gameName;
    // native_init/push/call state for the WAIT interception
    bool pendingWait = false;
    std::uint32_t pendingWaitMs = 0;
    int pushes = 0;
    std::uint32_t ticks = 0;
    std::atomic<bool> warnedOffThread{false};
    bool notesShown = false;  // the last frame published with the gate closed held notifications
    bool consoleDrew = false;  // the console appended draw items last tick
};
Core* g = nullptr;
alignas(16) std::uint64_t g_zero[4] = {};
thread_local bool t_inTickCallback = false;  // natives allowed, WAIT not
using BenchmarkPostPhysicsCallback = void (*)();
std::atomic<BenchmarkPostPhysicsCallback> benchmarkPostPhysics{};
std::atomic<void*> benchmarkPostPhysicsOwner{};  // module that holds the callback, cleared when it unregisters

// ------------------------------------------------------------------ keyboard
LRESULT CALLBACK HookedWndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    auto orig = reinterpret_cast<WNDPROC>(g->origWndProc.load());
    // The open console takes the keys: neither the game's window nor plugins see them.
    if (!g->guard.Latched() && console::KeyMessage(msg, w, l)) return 0;
    if (auto ev = TranslateKeyMessage(msg, w, l); ev && !g->guard.Latched())
        g->keys.Run(ev->vk, ev->down ? 1 : 0);
    return g->windowAnsi ? CallWindowProcA(orig, hwnd, msg, w, l) : CallWindowProcW(orig, hwnd, msg, w, l);
}

BOOL CALLBACK FindMainWindow(HWND hwnd, LPARAM out) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER)) return TRUE;
    *reinterpret_cast<HWND*>(out) = hwnd;
    return FALSE;
}

// Subclass the game window once it exists (it may appear after we start).
void TryInstallKeyboardHook() {
    if (g->window.load() || (g->keys.Size() == 0 && !console::Enabled())) return;
    HWND hwnd = nullptr;
    EnumWindows(FindMainWindow, reinterpret_cast<LPARAM>(&hwnd));
    if (!hwnd) return;
    g->windowAnsi = !IsWindowUnicode(hwnd);  // keep an ANSI window ANSI
    // Publish the original proc BEFORE swapping it in: the window thread may
    // deliver a message to HookedWndProc as soon as the swap happens.
    LONG_PTR orig = g->windowAnsi ? GetWindowLongPtrA(hwnd, GWLP_WNDPROC) : GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    if (!orig) return;
    g->origWndProc = orig;
    auto hook = reinterpret_cast<LONG_PTR>(&HookedWndProc);
    LONG_PTR prev = g->windowAnsi ? SetWindowLongPtrA(hwnd, GWLP_WNDPROC, hook)
                                  : SetWindowLongPtrW(hwnd, GWLP_WNDPROC, hook);
    if (prev != orig) {  // changed under us (or failed): put back what was there, try later
        if (prev) {
            if (g->windowAnsi) SetWindowLongPtrA(hwnd, GWLP_WNDPROC, prev);
            else SetWindowLongPtrW(hwnd, GWLP_WNDPROC, prev);
        }
        return;
    }
    g->window = hwnd;
    SHVI_LOG("keyboard: subclassed window %p (%s)", static_cast<void*>(hwnd), g->windowAnsi ? "ANSI" : "Unicode");
}

// ------------------------------------------------------------------ tick
// Logged from the tick (every 300 ticks) only when something but the frame count changed.
void LogOverlayStatusIfChanged() {
    static overlay::Status last{};
    static bool logged = false;
    overlay::Status s = overlay::GetStatus();
    if (logged && s.attached == last.attached && s.source == last.source && s.width == last.width &&
        s.height == last.height && s.format == last.format && s.disabled == last.disabled)
        return;
    logged = true;
    last = s;
    const char* src = s.source == overlay::QueueSource::Creation          ? "creation hook"
                      : s.source == overlay::QueueSource::ExecuteFallback ? "ExecuteCommandLists"
                                                                          : "none";
    SHVI_LOG("overlay status: %s, queue via %s, %ux%u format %u, %llu frames drawn%s",
             s.attached ? "attached" : "not attached", src, s.width, s.height, s.format,
             static_cast<unsigned long long>(s.frames), s.disabled ? ", DISABLED" : "");
}

// The guard latched: drop the menu and stop all overlay GPU work (the core is inert from here on).
// Any input block ends with it.
void OverlayOffForLatch() {
    console::Latched();  // tracing stops, the console closes for good
    draw::FinishTick(false);
    overlay::SetEnabled(false);
    input::State().Clear();
}

void ReloadChangedPlugins();  // hot reload, below

void OnTick() {  // game script thread, once per frame
    if (!g || g->guard.Latched()) return;
    trace::OursScope ours;  // every native call from here on is the hook's or a plugin's: not traced

    // Cheap periodic re-check: an anti-cheat client that shows up later latches us.
    if (g->ticks % 60 == 0) TryInstallKeyboardHook();
    if (++g->ticks % 300 == 0) {
        for (auto m : g->antiCheat)
            if (GetModuleHandleW(std::wstring(m).c_str()))
                g->guard.Latch("anti-cheat client module appeared at runtime");
        LogOverlayStatusIfChanged();
    }
    if (!g->guard.Latched()) g->guard.Report(g->profile->QueryMode(*g->invoker));
    if (g->guard.Latched()) {
        g->scheduler.KillAll();
        g->scheduler.Tick();  // reaps the fibers
        OverlayOffForLatch();  // the guard just latched: the menu vanishes, the overlay goes inert
        return;
    }
    // Before any plugin code runs this tick: no fiber, tick callback or draw item is in use here.
    if (g->hot.on) ReloadChangedPlugins();
    bool open = g->ready.Update(g->profile->GameReady(), g->guard.Allowed());
    if (g->ready.Changed())
        SHVI_LOG("game-ready gate %s", open ? "open: plugins run" : "closed: plugins paused");
    if (!open) {
        // Notifications and the console still draw with plugins paused (a hot reload in a loading screen or
        // the pause menu says what it did; the console's natives stay off until the gate opens). With
        // neither, the gate closing drops the last frame as before.
        const bool notes = toast::Default().Draw(draw::List());
        const bool drew = console::Tick(false);  // after the notifications: the console is on top
        if (notes || drew) draw::FinishTick(true);
        else if (g->ready.Changed() || g->notesShown || g->consoleDrew) draw::FinishTick(false);
        g->notesShown = notes;
        g->consoleDrew = drew;
        // Plugins are paused: the game gets its input back, unless the open console wants the keyboard.
        if (ConsoleWantsInputBlock()) {
            input::State().Request(input::kBlockKeyboard);
            input::State().Publish(GetTickCount64());
        } else {
            input::State().Clear();
        }
        return;
    }
    g->notesShown = false;
    t_inTickCallback = true;
    g->tickCallbacks.Run();
    t_inTickCallback = false;
    if (g->guard.Latched()) {
        OverlayOffForLatch();
        return;
    }
    g->scheduler.Tick();
    if (g->guard.Latched()) {
        OverlayOffForLatch();
        return;
    }
    toast::Default().Draw(draw::List());  // after every plugin's items: notifications sit on top
    // The console last, so it draws over everything. Its natives go through the gated invoker.
    g->consoleDrew = console::Tick(true);
    if (g->guard.Latched()) {
        OverlayOffForLatch();
        return;
    }
    // The WndProc path already swallows the console's keys; this also hides them from polling
    // (GetAsyncKeyState), which is how the layer feeds the game's keyboard bindings.
    if (ConsoleWantsInputBlock()) input::State().Request(input::kBlockKeyboard);
    draw::FinishTick(true);
    input::State().Publish(GetTickCount64());  // what plugins asked this tick holds until the next one
}

// ------------------------------------------------------------------ C ABI
void RemovePresentOwner(HMODULE owner);  // ABI 1.4, below
int RemoveGameHooks(void* target, void* owner);  // ABI 1.14, below
HMODULE ModuleOf(const void* address);    // below
// Plugins pass SHVI_THIS_MODULE: &__ImageBase, or (SDK >= the multi-platform SDK) a per-module
// anchor inside the image. Both name the same owner once mapped to the containing module.
void* OwnerOf(void* module) {
    HMODULE m = module ? ModuleOf(module) : nullptr;
    return m ? static_cast<void*>(m) : module;
}
void ApiLog(const char* m) { SHVI_LOG("[plugin] %s", m ? m : "(null)"); }
const char* ApiGameName() { return g ? g->gameName.c_str() : ""; }
std::uint32_t ApiGameBuild() { return g && g->profile ? g->profile->Build() : 0; }
int ApiIsBlocked() { return g && g->guard.Latched() ? 1 : 0; }

int ApiScriptRegister(void* module, shvi_script_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    g->scheduler.Add(OwnerOf(module), fn, user);
    return SHVI_OK;
}
void ApiModuleUnregister(void* module) {
    if (!g) return;
    module = OwnerOf(module);
    g->scheduler.RemoveOwner(module);
    g->tickCallbacks.RemoveOwner(module);
    g->keys.RemoveOwner(module);
    RemovePresentOwner(static_cast<HMODULE>(module));
    if (module) RemoveGameHooks(nullptr, module);  // before the plugin's detours go away
    overlay::TextureFreeOwner(module);  // GPU memory goes once the frames that may draw them are done
    // The post-physics callback is a raw pointer into the plugin: drop it before the plugin goes away.
    if (module && benchmarkPostPhysicsOwner.load(std::memory_order_acquire) == module) {
        benchmarkPostPhysics.store(nullptr, std::memory_order_release);
        benchmarkPostPhysicsOwner.store(nullptr, std::memory_order_release);
    }
}
// A plugin script ends its open script contexts before it yields (shvi.h script_context_enter).
void WaitInScript(std::uint32_t ms) {
    if (!FiberScheduler::InScript()) return;
    if (g && g->profile) g->profile->EndScriptContexts();
    FiberScheduler::Wait(ms);
}
void ApiScriptWait(std::uint32_t ms) { WaitInScript(ms); }

void ApiNativeInit(std::uint64_t hash) {
    if (!g || !g->invoker) return;
    g->pendingWait = g->waitHash && hash == g->waitHash;
    g->pendingWaitMs = 0;
    g->pushes = 0;
    g->invoker->Begin(hash);
}
void ApiNativePush64(std::uint64_t v) {
    if (!g || !g->invoker) return;
    if (g->pendingWait && g->pushes == 0) g->pendingWaitMs = static_cast<std::uint32_t>(v);
    ++g->pushes;
    g->invoker->Push64(v);
}
std::uint64_t* ApiNativeCall() {
    std::memset(g_zero, 0, sizeof(g_zero));
    if (!g || !g->invoker) return g_zero;
    if (!FiberScheduler::InScript() && !t_inTickCallback) {  // not on the game thread in a callback: refuse
        if (!g->warnedOffThread.exchange(true))
            SHVI_LOG("native_call outside a script callback refused (natives need the game's script thread)");
        return g_zero;
    }
    if (g->pendingWait) {
        g->pendingWait = false;
        WaitInScript(g->pendingWaitMs);
        // in a tick callback WAIT would stall the game thread: ignored (return instead)
        return g_zero;
    }
    return g->invoker->Call();
}
int ApiNativeExists(std::uint64_t hash) {
    if (!g || !g->invoker) return 0;
    return g->invoker->HasMapped(hash) ? 1 : 0;
}
std::uint64_t* ApiGlobalPtr(std::int32_t index) {
    if (!g || !g->profile || g->guard.Latched()) return nullptr;
    return g->profile->GlobalPtr(index);
}
HMODULE ModuleOf(const void* address) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCWSTR>(address), &m);
    return m;
}
int ApiKeyboardRegister(shvi_keyboard_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    // ABI 1.0 passes no module: the owner is the module that contains fn.
    g->keys.Add(ModuleOf(reinterpret_cast<const void*>(fn)), fn, user);
    return SHVI_OK;
}
int ApiTickRegister(void* module, shvi_tick_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    g->tickCallbacks.Add(OwnerOf(module), fn, user);
    return SHVI_OK;
}

bool InGameCallback(const char* what) {
    if (FiberScheduler::InScript() || t_inTickCallback) return true;
    if (!g->warnedOffThread.exchange(true))
        SHVI_LOG("%s outside a script callback refused (it needs the game's script thread)", what);
    return false;
}
int ApiWorldGetAll(std::uint32_t kind, shvi_entity_ref* out, int max) {
    if (!g || !g->profile || max < 0 || (max > 0 && !out)) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!InGameCallback("world_get_all")) return SHVI_E_NOT_READY;
    static_assert(sizeof(shvi_entity_ref) == 2 * sizeof(std::uint64_t));
    return g->profile->WorldGetAll(kind, reinterpret_cast<std::uint64_t*>(out), max);
}
void* ApiEntityPtr(const shvi_entity_ref* ref) {
    if (!g || !g->profile || !ref || g->guard.Latched()) return nullptr;
    if (!InGameCallback("entity_ptr")) return nullptr;
    return g->profile->EntityPtr(reinterpret_cast<const std::uint64_t*>(ref));
}

void* ApiStaticPtr(std::uint32_t program, std::uint32_t module, std::uint32_t field) {
    if (!g || !g->profile || g->guard.Latched()) return nullptr;
    if (!InGameCallback("static_ptr")) return nullptr;
    return g->profile->StaticPtr(program, module, field);
}

int ApiScriptFunctionCall(std::uint32_t program, std::uint32_t offset, const std::uint64_t* args, std::uint32_t argc,
                          std::uint64_t* ret, std::uint32_t retc) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if ((argc && !args) || (retc && !ret) || argc > 64 || retc > 64) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_function_call")) return SHVI_E_NOT_READY;
    return g->profile->CallScriptFunction(program, offset, args, argc, ret, retc);
}

int ApiScriptObjectPin(std::uint64_t object, std::uint64_t* pin) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!object || !pin) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_object_pin")) return SHVI_E_NOT_READY;
    return g->profile->PinScriptObject(object, pin);
}
int ApiScriptObjectUnpin(std::uint64_t pin) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (!pin) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_object_unpin")) return SHVI_E_NOT_READY;
    return g->profile->UnpinScriptObject(pin);
}

int ApiHudSubtitleShow(const char* text, std::int32_t durationMs) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!text) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("hud_subtitle_show")) return SHVI_E_NOT_READY;
    return g->profile->ShowSubtitle(text, durationMs);
}
int ApiHudSubtitleClear() {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!InGameCallback("hud_subtitle_clear")) return SHVI_E_NOT_READY;
    return g->profile->ClearSubtitle();
}
int ApiHudHelpShow(const char* text, std::int32_t durationMs, std::uint64_t* id) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!text || !id) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("hud_help_show")) return SHVI_E_NOT_READY;
    return g->profile->ShowHelp(text, durationMs, id);
}
int ApiHudHelpClear(std::uint64_t id) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!InGameCallback("hud_help_clear")) return SHVI_E_NOT_READY;
    return g->profile->ClearHelp(id);
}
int ApiScriptOwnerTick() {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!InGameCallback("script_owner_tick")) return SHVI_E_NOT_READY;
    return g->profile->OwnerTick();
}

int ApiScriptContextEnter(std::uint32_t program) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!program) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("script_context_enter")) return SHVI_E_NOT_READY;
    return g->profile->EnterScriptContext(program);
}
int ApiScriptNativeTask(std::uint64_t native, std::uint64_t taskType, const std::uint64_t* args, std::uint32_t argc,
                        std::uint64_t* task) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!args || !task || argc == 0 || argc > 15 || !taskType) return SHVI_E_INVALID_ARG;
    *task = 0;
    if (!InGameCallback("script_native_task")) return SHVI_E_NOT_READY;
    return g->profile->CallNativeTask(native, taskType, args, argc, task);
}
int ApiScriptTaskIsCompleted(std::uint64_t task, std::int32_t* done) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!task || !done) return SHVI_E_INVALID_ARG;
    *done = 0;
    if (!InGameCallback("script_task_is_completed")) return SHVI_E_NOT_READY;
    return g->profile->TaskIsCompleted(task, done);
}
int ApiScriptContextLeave() {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (!InGameCallback("script_context_leave")) return SHVI_E_NOT_READY;
    return g->profile->LeaveScriptContext();
}

// ABI 1.11.
// Collected during the tick, published at its end (OnTick); the game thread owns the pending flags.
int ApiInputBlock(std::uint32_t flags) {
    static_assert(SHVI_INPUT_BLOCK_KEYBOARD == input::kBlockKeyboard && SHVI_INPUT_BLOCK_PAD_NAV == input::kBlockPadNav);
    if (!g) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (flags & ~input::kBlockAll) return SHVI_E_INVALID_ARG;
    if (!InGameCallback("input_block")) return SHVI_E_NOT_READY;
    if (flags && !(flags & input::Supported())) return SHVI_E_UNSUPPORTED;
    input::State().Request(flags);
    return SHVI_OK;
}

// Any thread: queued, drawn by the tick (OnTick), also while the ready gate is closed.
int ApiNotify(const char* utf8, std::int32_t durationMs) {
    if (!g) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!utf8) return SHVI_E_INVALID_ARG;
    toast::Default().Push(utf8, durationMs);
    return SHVI_OK;
}

std::wstring Widen(const char* utf8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w.data(), n);
    return w;
}

// Any thread. A relative path is relative to the plugin's folder: GetModuleFileName answers with the
// plugin's path in shvi\plugins even for a hot-reload copy (hot_reload.h).
int ApiTextureLoad(void* module, const char* utf8Path, std::uint32_t* id) {
    if (id) *id = 0;
    if (!g) return SHVI_E_NOT_READY;
    if (!utf8Path || !*utf8Path || !id) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    std::wstring moduleFile;
    if (HMODULE m = module ? ModuleOf(module) : nullptr) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = GetModuleFileNameW(m, buf, static_cast<DWORD>(std::size(buf)));
        if (n > 0 && n < std::size(buf)) moduleFile.assign(buf, n);
    }
    std::uint32_t got = overlay::TextureAdd(overlay::ImagePath(moduleFile, Widen(utf8Path)), OwnerOf(module));
    if (!got) {
        SHVI_LOG("texture_load: %s not loaded (no such file next to the plugin, or too many images)", utf8Path);
        return SHVI_E_INVALID_ARG;
    }
    *id = got;
    return SHVI_OK;
}

// Script and tick callbacks only, like UI_DRAW_RECT: the draw list's producer side is the game thread.
int ApiDrawImage(std::uint32_t id, float x, float y, float w, float h, std::uint32_t rgba) {
    if (!g) return SHVI_E_NOT_READY;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!id || !(w > 0) || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h))
        return SHVI_E_INVALID_ARG;
    if (!InGameCallback("draw_image")) return SHVI_E_NOT_READY;
    if (!overlay::TextureExists(id)) return SHVI_E_INVALID_ARG;
    draw::List().AddImage(id, x, y, w, h, rgba);
    return SHVI_OK;
}

// ABI 1.12: the request itself is src/core/ped_create.h; this supplies its operations from the profile and core.
int ApiPedCreate(std::uint64_t model, float x, float y, float z, float heading, std::uint32_t timeoutMs,
                 shvi_entity_ref* out) {
    if (!out || !model) return SHVI_E_INVALID_ARG;
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    GameProfile& p = *g->profile;
    pedcreate::Ops ops;
    ops.blocked = [] { return g->guard.Latched(); };
    ops.inFiber = [] { return FiberScheduler::InScript(); };
    ops.supported = [&p] { return p.SupportsPedCreate(); };
    ops.ownerTick = [&p] { return p.OwnerTick(); };
    ops.start = [&p](std::uint64_t m, float px, float py, float pz, float h, std::uint64_t* task) {
        return p.PedCreateStart(m, px, py, pz, h, task);
    };
    ops.pin = [&p](std::uint64_t task, std::uint64_t* pin) { return p.PinScriptObject(task, pin); };
    ops.unpin = [&p](std::uint64_t pin) { return p.UnpinScriptObject(pin); };
    ops.isCompleted = [&p](std::uint64_t task, std::int32_t* done) { return p.TaskIsCompleted(task, done); };
    ops.readTask = [&p](std::uint64_t task, std::int32_t* status, std::uint64_t ref[2]) {
        return p.ReadCreationTask(task, status, ref);
    };
    ops.setVisible = [](const std::uint64_t ref[2]) {
        if (!g->invoker) return;
        g->invoker->Begin(shvi_engine_hash("SET_ENTITY_VISIBLE"));
        g->invoker->Push64(ref[0]);
        g->invoker->Push64(ref[1]);
        g->invoker->Push64(1);
        g->invoker->Call();
    };
    ops.wait = [](std::uint32_t ms) { WaitInScript(ms); };
    ops.nowMs = [] { return static_cast<std::uint64_t>(GetTickCount64()); };
    ops.log = [](const std::string& m) { SHVI_LOG("%s", m.c_str()); };
    return pedcreate::Run(ops, model, x, y, z, heading, timeoutMs, out);
}

// ABI 1.13: the title image the core started on (host.exe), with SizeOfImage from its own PE header.
void* ApiGameImage(std::size_t* size) {
    if (size) *size = 0;
    if (!g || !g->host.exe || g->guard.Latched()) return nullptr;
    static const std::size_t imageSize = [] {
        auto exe = pe::Module::FromLoaded(g->host.exe);
        return exe ? exe->image.size : std::size_t{0};
    }();
    if (size) *size = imageSize;
    return g->host.exe;
}

// ABI 1.14 game_find: the pattern in the title's executable sections. Exactly one match, or none.
void* ApiGameFind(const char* pattern, std::uint32_t* matches) {
    if (matches) *matches = 0;
    if (!g || !g->host.exe || g->guard.Latched()) return nullptr;
    gamecode::Pattern p;
    if (!gamecode::Parse(pattern, &p)) return nullptr;
    static const std::vector<pe::Region> code = [] {
        auto exe = pe::Module::FromLoaded(g->host.exe);
        return exe ? exe->ExecutableRegions() : std::vector<pe::Region>{};
    }();
    std::uint32_t count = 0;
    const std::uint8_t* first = nullptr;
    for (const pe::Region& r : code)
        gamecode::Scan(p, reinterpret_cast<const std::uint8_t*>(r.begin), r.size, gamecode::kMatchLimit, &count, &first);
    if (matches) *matches = count;
    return count == 1 ? const_cast<std::uint8_t*>(first) : nullptr;
}

// ABI 1.14 game_call: on the script thread, with a fault turned into a status.
struct GameCallJob {
    void* fn;
    const std::uint64_t* args;
    std::uint32_t argc;
    std::uint64_t result;
};
void RunGameCall(void* p) {
    auto* j = static_cast<GameCallJob*>(p);
    j->result = gamecode::Call(j->fn, j->args, j->argc);
}
bool SehRunGameCall(GameCallJob* job) {
    __try {
        RunGameCall(job);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
int ApiGameCall(void* function, std::uint32_t flags, const std::uint64_t* args, std::uint32_t argc, std::uint64_t* ret) {
    if (!g || !g->profile) return SHVI_E_NOT_READY;
    if (!function || (argc && !args) || argc > SHVI_CALL_MAX_ARGS || (flags & ~SHVI_CALL_SCRIPT_HEAP))
        return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    if (!InGameCallback("game_call")) return SHVI_E_NOT_READY;
    GameCallJob job{function, args, argc, 0};
    if (flags & SHVI_CALL_SCRIPT_HEAP) {
        const int rc = g->profile->RunInScriptHeap(RunGameCall, &job);
        if (rc != SHVI_OK) return rc;
    } else if (!SehRunGameCall(&job)) {
        SHVI_LOG("game_call %p faulted", function);
        return SHVI_E_FAILED;
    }
    if (ret) *ret = job.result;
    return SHVI_OK;
}

// ABI 1.14 game_hook: MinHook detours owned by the plugin that asked. Entries stay in the list until removed.
struct GameHook {
    void* target;
    void* owner;
};
std::mutex g_hooksMu;
std::vector<GameHook> g_hooks;

int ApiGameHook(void* module, void* target, void* detour, void** original) {
    if (!g || !target || !detour || !original) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    *original = nullptr;
    std::lock_guard<std::mutex> lock(g_hooksMu);
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return SHVI_E_UNSUPPORTED;
    MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st == MH_OK) {
        st = MH_EnableHook(target);
        if (st != MH_OK) MH_RemoveHook(target);
    }
    if (st != MH_OK) {
        *original = nullptr;
        SHVI_LOG("game_hook %p: %s", target, MH_StatusToString(st));
        return SHVI_E_FAILED;
    }
    g_hooks.push_back({target, OwnerOf(module)});
    return SHVI_OK;
}
int RemoveGameHooks(void* target, void* owner) {  // by target, or every hook of an owner
    std::lock_guard<std::mutex> lock(g_hooksMu);
    int removed = 0;
    for (auto it = g_hooks.begin(); it != g_hooks.end();) {
        if ((target && it->target == target) || (owner && it->owner == owner)) {
            MH_DisableHook(it->target);
            MH_RemoveHook(it->target);
            it = g_hooks.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}
int ApiGameUnhook(void* target) {
    if (!g || !target) return SHVI_E_INVALID_ARG;
    return RemoveGameHooks(target, nullptr) ? SHVI_OK : SHVI_E_INVALID_ARG;
}

// ABI 1.4: each plugin registration is its own overlay callback (a trampoline with
// {fn, user} as its user pointer), so a faulting plugin is dropped alone. Entries
// are never freed: a present in flight on this thread may still hold one.
struct PresentEntry {
    shvi_present_fn fn;
    void* user;
    HMODULE owner;
    bool active;
};
std::mutex g_presentMu;
std::vector<PresentEntry*> g_presents;

void PresentTrampoline(const overlay::PresentContext& c, void* p) {
    auto* e = static_cast<PresentEntry*>(p);
    if (!g || g->guard.Latched()) return;
    shvi_present_info info{};
    info.struct_size = sizeof(info);
    info.width = c.width;
    info.height = c.height;
    info.format = c.format;
    info.swap_chain = c.swapChain;
    info.device = c.device;
    info.queue = c.queue;
    info.command_list = c.list;
    info.back_buffer_index = c.backBufferIndex;
    e->fn(&info, e->user);
}

int ApiPresentRegister(shvi_present_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    if (g->guard.Latched()) return SHVI_E_BLOCKED;
    // The overlay's lock is taken outside g_presentMu: a present callback may call us.
    auto* e = new PresentEntry{fn, user, ModuleOf(reinterpret_cast<const void*>(fn)), true};
    {
        std::lock_guard<std::mutex> lock(g_presentMu);
        for (PresentEntry* o : g_presents)
            if (o->active && o->fn == fn && o->user == user) {
                delete e;
                return SHVI_E_INVALID_ARG;
            }
        g_presents.push_back(e);
    }
    int rc = overlay::RegisterPresent(&PresentTrampoline, e);
    if (rc != SHVI_OK) {
        std::lock_guard<std::mutex> lock(g_presentMu);
        e->active = false;
    }
    return rc;
}

// Marks matching entries inactive, then drops them from the overlay (outside g_presentMu).
template <class Match>
int DropPresents(Match match) {
    std::vector<PresentEntry*> drop;
    {
        std::lock_guard<std::mutex> lock(g_presentMu);
        for (PresentEntry* e : g_presents)
            if (e->active && match(*e)) {
                e->active = false;
                drop.push_back(e);
            }
    }
    for (PresentEntry* e : drop) overlay::UnregisterPresent(&PresentTrampoline, e);  // may be gone (faulted)
    return static_cast<int>(drop.size());
}

int ApiPresentUnregister(shvi_present_fn fn, void* user) {
    if (!g || !fn) return SHVI_E_INVALID_ARG;
    return DropPresents([&](const PresentEntry& e) { return e.fn == fn && e.user == user; }) ? SHVI_OK
                                                                                            : SHVI_E_INVALID_ARG;
}

void RemovePresentOwner(HMODULE owner) {
    DropPresents([&](const PresentEntry& e) { return e.owner == owner; });
}

const shvi_api g_api = {
    sizeof(shvi_api), SHVI_ABI_MAJOR, SHVI_ABI_MINOR,
    ApiLog, ApiGameName, ApiGameBuild, ApiIsBlocked,
    ApiScriptRegister, ApiModuleUnregister, ApiScriptWait,
    ApiNativeInit, ApiNativePush64, ApiNativeCall,
    ApiGlobalPtr, ApiKeyboardRegister,
    ApiTickRegister,  // 1.1
    ApiWorldGetAll, ApiEntityPtr,  // 1.2
    ApiStaticPtr,                  // 1.3
    ApiPresentRegister, ApiPresentUnregister,  // 1.4
    ApiNativeExists,                           // 1.5
    ApiScriptFunctionCall,                     // 1.6
    ApiScriptObjectPin, ApiScriptObjectUnpin,  // 1.7
    ApiHudSubtitleShow, ApiHudSubtitleClear, ApiHudHelpShow, ApiHudHelpClear,  // 1.8
    ApiScriptContextEnter, ApiScriptContextLeave,                              // 1.9
    ApiScriptNativeTask, ApiScriptTaskIsCompleted,                             // 1.9
    ApiScriptOwnerTick,                                                        // 1.10
    ApiInputBlock, ApiNotify, ApiTextureLoad, ApiDrawImage,                    // 1.11
    ApiPedCreate,                                                              // 1.12
    ApiGameImage,                                                              // 1.13
    ApiGameFind, ApiGameCall, ApiGameHook, ApiGameUnhook,                      // 1.14
};

// ------------------------------------------------------------------ startup
std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring PluginsDir() { return g->host.shviDir + L"\\plugins"; }

// No C++ objects in these two: __try can't coexist with unwinding in one frame.
bool SehPluginLoad(shvi_plugin_load_fn load, int* rc, DWORD* code) {
    __try {
        *rc = load(&g_api);
        return true;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool SehPluginUnload(shvi_plugin_unload_fn unload, DWORD* code) {
    __try {
        unload();
        return true;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Hot reload: a fresh copy of shvi\plugins\<name>, or empty when the copy could not be made (the
// file is probably still being written: try again later).
std::wstring CopyPlugin(const std::wstring& name) {
    std::string error;
    std::wstring copy = g->hot.store->Copy(PluginsDir() + L"\\" + name, &error);
    if (copy.empty()) SHVI_LOG("plugin %s: %s; not loaded yet", Narrow(name).c_str(), error.c_str());
    return copy;
}

// Loads shvi\plugins\<name>, or the copy made of it by CopyPlugin, and calls its shvi_plugin_load.
PluginRecord LoadPlugin(const std::wstring& name, const std::wstring& copy) {
    PluginRecord r;
    r.name = name;
    r.copy = copy;
    const std::string n = Narrow(name);
    std::wstring path = PluginsDir() + L"\\" + name;
    DWORD flags = LOAD_WITH_ALTERED_SEARCH_PATH;
    if (!copy.empty()) {
        path = copy;
        // DLLs the plugin depends on still come from shvi\plugins (AddDllDirectory in StartHotReload).
        flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
    }
    HMODULE m = LoadLibraryExW(path.c_str(), nullptr, flags);
    if (!m) {
        SHVI_LOG("plugin %s: LoadLibrary failed (%lu)", n.c_str(), GetLastError());
        if (!r.copy.empty()) g->hot.store->Discard(r.copy);
        r.copy.clear();
        return r;
    }
    auto load = reinterpret_cast<shvi_plugin_load_fn>(GetProcAddress(m, "shvi_plugin_load"));
    if (!load) {
        SHVI_LOG("plugin %s: no shvi_plugin_load export, skipped", n.c_str());
        FreeLibrary(m);
        if (!r.copy.empty()) g->hot.store->Discard(r.copy);
        r.copy.clear();
        return r;
    }
    r.module = m;
    DWORD code = 0;
    if (!SehPluginLoad(load, &r.rc, &code)) {
        SHVI_LOG("plugin %s: shvi_plugin_load faulted (0x%08lX)", n.c_str(), static_cast<unsigned long>(code));
        r.rc = SHVI_E_INVALID_ARG;
    } else {
        SHVI_LOG("plugin %s: load returned %d%s", n.c_str(), r.rc, r.copy.empty() ? "" : " (from a copy)");
    }
    // A plugin that failed stays loaded (it may have started threads), with nothing registered.
    if (r.rc != SHVI_OK) ApiModuleUnregister(m);
    return r;
}

// Game thread, between ticks (no plugin code runs on it). Stops everything the plugin registered,
// then unloads it. false: the module was kept loaded (a keyboard callback did not return).
bool UnloadPlugin(PluginRecord& r) {
    const std::string n = Narrow(r.name);
    if (!r.module) return true;
    if (r.rc == SHVI_OK) {
        // The plugin's own cleanup first: it ends its threads and releases what it holds.
        if (auto unload = reinterpret_cast<shvi_plugin_unload_fn>(GetProcAddress(r.module, "shvi_plugin_unload"))) {
            DWORD code = 0;
            if (!SehPluginUnload(unload, &code))
                SHVI_LOG("plugin %s: shvi_plugin_unload faulted (0x%08lX)", n.c_str(), static_cast<unsigned long>(code));
        }
    }
    ApiModuleUnregister(r.module);  // tick, keyboard and present callbacks (presents wait for a frame in flight)
    std::size_t fibers = g->scheduler.DropOwnerNow(r.module);
    if (!g->keys.WaitIdle(1000)) {
        // A keyboard callback is still running on the window thread: unloading now could pull its code away.
        SHVI_LOG("plugin %s: a keyboard callback did not return; the old module stays loaded", n.c_str());
        r.module = nullptr;
        return false;
    }
    FreeLibrary(r.module);
    // A plugin that loaded itself again (LoadLibrary on its own path) is not gone yet: say so.
    HMODULE still = nullptr;
    if (!r.copy.empty() && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, r.copy.c_str(), &still))
        SHVI_LOG("plugin %s: still loaded after FreeLibrary (it holds a reference to itself)", n.c_str());
    else if (g->hot.on)
        g->hot.store->Discard(r.copy);
    SHVI_LOG("plugin %s: unloaded (%zu script%s stopped)", n.c_str(), fibers, fibers == 1 ? "" : "s");
    r.module = nullptr;
    r.copy.clear();
    return true;
}

void LoadPlugins() {
    auto files = reload::ListDir(PluginsDir(), L".asi");
    if (files.empty()) {
        SHVI_LOG("no plugins in %s", Narrow(PluginsDir()).c_str());
        if (g->hot.on) g->hot.watcher.Prime(files);
        return;
    }
    std::vector<reload::DirEntry> loaded;  // the watcher's baseline: a file not in it is tried again
    for (auto& f : files) {
        std::wstring copy;
        if (g->hot.on && (copy = CopyPlugin(f.name)).empty()) continue;
        g->plugins.push_back(LoadPlugin(f.name, copy));
        loaded.push_back(f);
    }
    if (g->hot.on) g->hot.watcher.Prime(loaded);
}

PluginRecord* FindPlugin(const std::wstring& name) {
    for (auto& p : g->plugins)
        if (_wcsicmp(p.name.c_str(), name.c_str()) == 0) return &p;
    return nullptr;
}

// Hot reload (game thread, once per tick; scans the folder every kScanEveryMs): a plugin whose file
// was rebuilt is unloaded and loaded again from a fresh copy, a new file is loaded, a deleted one is
// unloaded. Only after the file has stayed the same for the watcher's settle time.
void ReloadChangedPlugins() {
    std::uint64_t now = GetTickCount64();
    if (now < g->hot.nextScanMs) return;
    g->hot.nextScanMs = now + HotReload::kScanEveryMs;
    for (const auto& c : g->hot.watcher.Update(reload::ListDir(PluginsDir(), L".asi"), now)) {
        const std::string n = Narrow(c.name);
        PluginRecord* old = FindPlugin(c.name);
        if (c.kind == reload::Watcher::Kind::Removed) {
            SHVI_LOG("hot reload: %s was deleted", n.c_str());
            if (old && old->module) toast::Default().Push(n + " unloaded", 0);
            if (old && UnloadPlugin(*old)) std::erase_if(g->plugins, [&](const PluginRecord& p) { return &p == old; });
            g->hot.watcher.Commit(c.name, std::nullopt);
            continue;
        }
        // Copy first: while the new file can't be read yet, the old plugin keeps running.
        std::wstring copy = CopyPlugin(c.name);
        if (copy.empty()) continue;  // the next scan tries again
        SHVI_LOG("hot reload: %s %s", n.c_str(), c.kind == reload::Watcher::Kind::Added ? "is new" : "changed");
        g->hot.watcher.Commit(c.name, c.stamp);  // done or failed for good: not again until it changes again
        const bool wasLoaded = old && old->module;
        if (wasLoaded && !UnloadPlugin(*old)) {
            g->hot.store->Discard(copy);
            toast::Default().Push(n + " stopped, not reloaded (a key callback did not return)", 0);
            continue;
        }
        PluginRecord fresh = LoadPlugin(c.name, copy);
        const bool ok = fresh.module && fresh.rc == SHVI_OK;
        toast::Default().Push(n + (wasLoaded ? (ok ? " reloaded" : " failed to reload") : (ok ? " loaded" : " failed to load")),
                               0);
        if (old) *old = std::move(fresh);
        else g->plugins.push_back(std::move(fresh));
    }
}

// Before LoadPlugins. Off unless shvi\hot_reload.on exists.
void StartHotReload() {
    if (GetFileAttributesW((g->host.shviDir + L"\\hot_reload.on").c_str()) == INVALID_FILE_ATTRIBUTES) return;
    wchar_t temp[MAX_PATH + 1];
    DWORD n = GetTempPathW(static_cast<DWORD>(std::size(temp)), temp);
    if (n == 0 || n > MAX_PATH) {
        SHVI_LOG("hot reload: no temp folder; off");
        return;
    }
    wchar_t longTemp[MAX_PATH * 2];
    DWORD ln = GetLongPathNameW(temp, longTemp, static_cast<DWORD>(std::size(longTemp)));
    std::wstring root = (ln && ln < std::size(longTemp) ? std::wstring(longTemp, ln) : std::wstring(temp, n));
    if (!root.empty() && (root.back() == L'\\' || root.back() == L'/')) root.pop_back();
    root += L"\\shvi-plugins";
    std::string error;
    if (!reload::InstallModuleNameHook(root, PluginsDir(), &error)) {
        // Without it a plugin would see its copy's path and miss the files beside its .asi.
        SHVI_LOG("hot reload: GetModuleFileName not hooked (%s); off", error.c_str());
        return;
    }
    g->hot.store = std::make_unique<reload::ShadowStore>(root);
    g->hot.store->SweepStale();
    AddDllDirectory(PluginsDir().c_str());
    g->hot.on = true;
    SHVI_LOG("hot reload: on; plugins load from copies in %s and reload when their file changes",
             Narrow(root).c_str());
}

// Off unless shvi\console.on exists. The console's natives run in OnTick through the gated invoker (never
// while the online guard says no), by the names in the profile's native table.
void StartConsole() {
    console::Env env;
    env.dir = g->host.shviDir;
    if (const NativeTable* t = g->profile->LoadedNatives()) env.natives = t->natives;
    env.call = [](std::uint64_t hash, const std::vector<std::uint64_t>& cells, std::uint64_t ret[4], std::string* why) {
        std::memset(ret, 0, 4 * sizeof(std::uint64_t));
        if (g->guard.Latched() || !g->guard.Allowed()) return *why = "refused: the online guard is not clear", false;
        if (g->waitHash && hash == g->waitHash) return *why = "WAIT would stall the game (console.run has wait MS)", false;
        if (!g->invoker->HasMapped(hash)) return *why = "not bound in this build", false;
        g->invoker->Begin(hash);
        for (std::uint64_t c : cells) g->invoker->Push64(c);
        std::memcpy(ret, g->invoker->Call(), 4 * sizeof(std::uint64_t));
        if (g->invoker->LastCallFailed()) return *why = "faulted or denied (shvi.log says which)", false;
        return true;
    };
    env.handler = [](const NativeEntry& e) -> void* {
        NativeTarget t = g->profile->FindTarget(EngineHash(e.name));
        return t.thunk == &detail::ViNativeThunk ? t.fn : nullptr;  // VI script natives only
    };
    env.caller = []() -> std::string {
        std::uintptr_t thread = 0;
        std::uint32_t program = 0;
        if (!g->profile->CurrentScript(&thread, &program)) return {};
        char b[64];
        std::snprintf(b, sizeof b, "script 0x%08X thread 0x%llX", program, static_cast<unsigned long long>(thread));
        return b;
    };
    console::Start(std::move(env));
}

// Everything after the first Resolve: more tries while the code is still packed, then the
// invoker, plugins and the tick hook. Runs on the caller's thread, or on a background thread
// for a hosted start whose first Resolve asked for a retry.
int FinishStart(std::unique_ptr<Core> core, pe::Module exe, ResolveResult rr, std::string scanLog) {
    HostInfo& host = core->host;
    for (int attempt = 1; attempt < 240 && rr == ResolveResult::Retry; ++attempt) {  // ~2 min: packed code
        Sleep(500);
        rr = core->profile->Resolve(host, exe, &scanLog);
    }
    SHVI_LOG("signature scan:\n%s", scanLog.c_str());
    if (rr != ResolveResult::Ok) {
        SHVI_LOG("required signatures missing for %s build %u; staying inert", core->gameName.c_str(),
                 core->profile->Build());
        overlay::SetEnabled(false);
        return SHVI_E_UNSUPPORTED;
    }

    GameProfile* prof = core->profile.get();
    core->invoker = std::make_unique<Invoker>([prof](std::uint64_t h) { return prof->FindTarget(h); },
                                              prof->VectorFixup());
    Core* raw = core.get();
    core->invoker->SetGate([raw] { return raw->guard.Allowed(); });
    core->invoker->SetFaultRecovery(prof->NativeFaultRecovery());
    std::wstring cm = host.shviDir + L"\\crossmap\\" + std::to_wstring(prof->Build()) + L".txt";
    if (core->crossmap.LoadFile(cm)) {
        core->invoker->SetCrossmap(&core->crossmap);
        SHVI_LOG("crossmap: %zu entries", core->crossmap.size());
    }
    std::size_t badDeny = 0;
    if (core->denylist.LoadFile(host.shviDir + L"\\denylist.txt", &badDeny)) {
        core->invoker->SetDenylist(&core->denylist);
        SHVI_LOG("denylist: %zu natives denied (%zu bad lines)", core->denylist.size(), badDeny);
    }
    core->waitHash = prof->WaitNativeHash();

    g = core.release();  // lives for the process
    StartConsole();
    StartHotReload();
    LoadPlugins();
    g_postPhysicsHook.store(&RunBenchmarkPostPhysicsCallback, std::memory_order_release);
    if (!g->profile->InstallTick(&OnTick)) {
        SHVI_LOG("tick hook failed; staying inert");
        overlay::SetEnabled(false);
        g->guard.Latch("tick hook failed");
        return SHVI_E_UNSUPPORTED;
    }
    input::Install();  // ABI 1.11 input_block; the hooks pass everything through until a plugin asks
    std::size_t running = 0;
    for (auto& p : g->plugins) running += p.module && p.rc == SHVI_OK;
    SHVI_LOG("ready: %zu plugin(s); scripts start after %d offline ticks", running, OnlineGuard::kArmTicks);
    return SHVI_OK;
}

// Proxy: the process image is the game. Hosted: the host (VIctory) calls us before title code
// runs, so Resolve runs once here and a Retry finishes on a background thread instead of
// blocking the host. Runner: a runner (larp) mapped the title itself and the log is open.
// ModsFolder: a layer loaded us from its mods folder; like Runner, on our own thread, the log
// open, and title code may already run.
enum class StartKind { Proxy, Hosted, Runner, ModsFolder };

const char* StartKindName(StartKind kind) {
    switch (kind) {
    case StartKind::Hosted: return "hosted";
    case StartKind::Runner: return "runner";
    case StartKind::ModsFolder: return "mods-folder";
    default: return "proxy";
    }
}

std::wstring ParentDir(const std::wstring& path) {
    auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

// shvi\crash_report.off: no crash reports.
void StartCrashReports(const HostInfo& host, StartKind kind) {
    if (GetFileAttributesW((host.shviDir + L"\\crash_report.off").c_str()) != INVALID_FILE_ATTRIBUTES) {
        SHVI_LOG("crash reports: off (shvi\\crash_report.off)");
        return;
    }
    crash::GuardOptions o;
    o.helperPath = host.shviDir + L"\\shvi_crash.exe";
    o.shviDir = host.shviDir;
    o.titleBase = host.exe;
    o.titleName = host.exeName;
    std::string version = host.version.ToString();
    o.titleVersion.assign(version.begin(), version.end());
    o.coreVersion = L"ABI " + std::to_wstring(SHVI_ABI_MAJOR) + L"." + std::to_wstring(SHVI_ABI_MINOR);
    if (auto exe = pe::Module::FromLoaded(host.exe)) o.titleSize = exe->image.size;
    if (kind == StartKind::Runner) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
        std::wstring runnerDir = ParentDir(std::wstring(buf, n));
        o.logDirs = {runnerDir + L"\\logs", ParentDir(runnerDir) + L"\\logs"};
    }
    std::string error;
    if (crash::InstallGuard(o, &error)) SHVI_LOG("crash reports: on, saved to shvi\\crashes");
    else SHVI_LOG("crash reports: not started: %s", error.c_str());
}

int Start(HostInfo hostIn, StartKind kind) {
    const bool hosted = kind == StartKind::Hosted;
    auto core = std::make_unique<Core>();
    core->host = std::move(hostIn);
    HostInfo& host = core->host;

    CreateDirectoryW(host.shviDir.c_str(), nullptr);
    if (kind == StartKind::Proxy || kind == StartKind::Hosted) log::Init(host.shviDir + L"\\shvi.log");
    SHVI_LOG("ScriptHook VI core, ABI %d.%d. Host %s %s (%s start)", SHVI_ABI_MAJOR, SHVI_ABI_MINOR,
             Narrow(host.exeName).c_str(), host.version.ToString().c_str(), StartKindName(kind));
    StartCrashReports(host, kind);

    std::vector<std::unique_ptr<GameProfile>> profiles = CreateGta6Profiles();
    for (auto& p : profiles)
        if (p->Matches(host)) { core->profile = std::move(p); break; }
    if (!core->profile) {
        SHVI_LOG("unsupported host executable; staying inert");
        return SHVI_E_UNSUPPORTED;
    }
    core->gameName = core->profile->Name();

    // Preflight guard: before touching any game code.
    core->antiCheat = core->profile->AntiCheatModules();
    auto flags = core->profile->OnlineCommandLineFlags();
    auto pre = OnlineGuard::Check(core->antiCheat, flags, GetCommandLineW(),
                                  [](std::wstring_view m) { return GetModuleHandleW(std::wstring(m).c_str()) != nullptr; });
    if (!pre.ok) {
        SHVI_LOG("preflight refused: %s", pre.reason.c_str());
        return SHVI_E_BLOCKED;
    }

    // T7.1 overlay: generic DXGI hooks, in before the host creates its swap chain when we can.
    // A failure is logged and the hook runs on without drawing.
    // shvi\overlay.off: no DXGI hooks at all (to tell the overlay's effects apart from the host's).
    if (GetFileAttributesW((host.shviDir + L"\\overlay.off").c_str()) != INVALID_FILE_ATTRIBUTES) {
        SHVI_LOG("overlay: off (shvi\\overlay.off)");
    } else if (overlay::Install(&draw::List())) {
        bool pattern = GetFileAttributesW((host.shviDir + L"\\overlay_test.on").c_str()) != INVALID_FILE_ATTRIBUTES;
        overlay::SetTestPattern(pattern);
        SHVI_LOG("overlay: installed%s", pattern ? "; test pattern on (shvi\\overlay_test.on)" : "");
    } else {
        SHVI_LOG("overlay: not installed; plugins run without drawing");
    }

    auto exe = pe::Module::FromLoaded(host.exe);
    if (!exe) {
        overlay::SetEnabled(false);
        return SHVI_E_UNSUPPORTED;
    }
    std::string scanLog;
    ResolveResult rr = core->profile->Resolve(host, *exe, &scanLog);
    if (hosted && rr == ResolveResult::Retry) {
        SHVI_LOG("hosted start: signatures need runtime data; resolving on a background thread");
        std::thread(FinishStart, std::move(core), std::move(*exe), rr, std::move(scanLog)).detach();
        return SHVI_OK;
    }
    return FinishStart(std::move(core), std::move(*exe), rr, std::move(scanLog));
}

bool AnyProfileMatches(const std::wstring& exePath) {
    HostInfo probe;
    probe.exePath = exePath;
    auto slash = exePath.find_last_of(L"\\/");
    probe.exeName = slash == std::wstring::npos ? exePath : exePath.substr(slash + 1);
    for (auto& p : CreateGta6Profiles())
        if (p->Matches(probe)) return true;
    return false;
}

std::wstring CoreDir() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&CoreDir), &self);
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(self, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring path(buf, n);
    auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

// Set when shvi_core_start, victory_on_title_mapped or the mods-folder thread has taken the one
// start of this process.
std::atomic<bool> g_startClaimed{false};

// shvi_core_start, victory_on_title_mapped and the mods-folder thread share one start per process.
// Nothing may wait for a long time inside it: the other caller would block behind the wait.
int StartOnce(int (*start)(const void*), const void* arg) {
    static std::once_flag once;
    static int rc = SHVI_E_NOT_READY;
    std::call_once(once, [&] {
        g_startClaimed.store(true, std::memory_order_release);
        rc = start(arg);
    });
    return rc;
}

// The process image is a runner such as larp. It names the title on its command line and maps
// the title itself, so wait until that image is in memory with its imports bound. Runs outside
// StartOnce, and stops waiting once a hosted start (victory_on_title_mapped) has taken over.
int FindTitleInRunner(const std::wstring& runnerPath, HostInfo* out) {
    constexpr DWORD kPollMs = 100;
    constexpr DWORD kTimeoutMs = 10 * 60 * 1000;
    if (g_startClaimed.load(std::memory_order_acquire)) return SHVI_E_NOT_READY;
    std::wstring shviDir = CoreDir();
    CreateDirectoryW(shviDir.c_str(), nullptr);
    log::Init(shviDir + L"\\shvi.log");
    SHVI_LOG("ScriptHook VI core, ABI %d.%d. Runner %s; looking for the title on its command line", SHVI_ABI_MAJOR,
             SHVI_ABI_MINOR, Narrow(runnerPath).c_str());

    std::optional<title::TitleFile> file;
    for (const auto& arg : title::ExeArguments(GetCommandLineW())) {
        if (!AnyProfileMatches(arg)) continue;
        file = title::ReadTitleFile(arg);
        if (file) break;
        SHVI_LOG("title %s: cannot read its PE header", Narrow(arg).c_str());
    }
    if (!file) {
        SHVI_LOG("no supported title on the command line; staying inert");
        return SHVI_E_UNSUPPORTED;
    }
    SHVI_LOG("title %s (build %u); waiting for the runner to map it", Narrow(file->path).c_str(), file->timeDateStamp);

    std::uintptr_t base = 0;
    DWORD waited = 0;
    for (; waited < kTimeoutMs; waited += kPollMs) {
        if (g_startClaimed.load(std::memory_order_acquire)) {
            SHVI_LOG("another start took over; no longer waiting for the title");
            return SHVI_E_NOT_READY;
        }
        base = title::FindRunningTitle(*file);
        if (base) break;
        Sleep(kPollMs);
    }
    if (!base) {
        SHVI_LOG("title not found in memory after %lu s; staying inert", waited / 1000);
        return SHVI_E_UNSUPPORTED;
    }
    SHVI_LOG("title mapped at %p with imports bound, after %lu ms", reinterpret_cast<void*>(base), waited);
    *out = HostInfoFromTitle(reinterpret_cast<HMODULE>(base), file->path);
    out->shviDir = shviDir;
    return SHVI_OK;
}

// Proxy path: the process image is the game, or a runner that maps it.
int ProxyStart() {
    HMODULE exe = GetModuleHandleW(nullptr);
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(exe, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring exePath(buf, n);
    if (AnyProfileMatches(exePath)) {
        return StartOnce(
            [](const void* p) {
                auto* path = static_cast<const std::wstring*>(p);
                return Start(HostInfoFromTitle(GetModuleHandleW(nullptr), *path), StartKind::Proxy);
            },
            &exePath);
    }
    HostInfo host;
    int rc = FindTitleInRunner(exePath, &host);
    // On a lost race StartOnce hands back the winner's result.
    if (rc != SHVI_OK && !g_startClaimed.load(std::memory_order_acquire)) return rc;
    return StartOnce(
        [](const void* p) {
            auto* h = static_cast<const HostInfo*>(p);
            if (h->exePath.empty()) return SHVI_E_NOT_READY;  // only reached if the wait failed
            return Start(*h, StartKind::Runner);
        },
        &host);
}

// ---- mods-folder start: an unpatched VIctory, a VIctory fork or darner loads every DLL in its
// mods folder; nobody calls shvi_core_start or victory_on_title_mapped.

// The Xbox build's CodeView record names this PDB, whatever the layer calls the module; VIctory
// and its forks load the title as victory-image-<hash>.dll, darner as darner-image-<hash>.dll.
// Under 64 MB: only the title's own DLLs (Bink, XCurl, ...) are loaded so far.
title::GameImageRule ModsFolderImageRule() {
    return {{"game_scarlett_master.pdb"}, {L"victory-image-", L"darner-image-"}, 64u << 20};
}

// <mods>\ScriptHookVI.dll keeps its files in <mods>\shvi: the layer loads only files directly in the
// mods folder, so the plugins in <mods>\shvi\plugins stay ours to load.
std::wstring ModsShviDir() { return CoreDir() + L"\\shvi"; }

// The title's path for the profile match and the log: the exe the layer's command line names
// (VIctory: `victory.exe run <game>\game_scarlett_master.exe`), else the exe the image's PDB was
// linked for. The module's own name is the layer's (victory-image-<hash>.dll) and no profile knows it.
std::wstring TitlePathFor(const title::LoadedImage& img, const std::optional<title::TitleFile>& arg) {
    if (arg) return arg->path;
    std::wstring fromPdb = title::ExeNameFromPdb(img.pdbPath);
    return fromPdb.empty() ? img.name : fromPdb;
}

// Waits until the layer has the title in memory. Runs outside StartOnce on our own thread, and
// stops waiting once another start has claimed the process.
int FindTitleInModsFolder(HostInfo* out) {
    constexpr DWORD kPollMs = 100;
    constexpr DWORD kSettleMs = 1000;
    constexpr DWORD kTimeoutMs = 10 * 60 * 1000;
    if (g_startClaimed.load(std::memory_order_acquire)) return SHVI_E_NOT_READY;
    std::wstring shviDir = ModsShviDir();
    CreateDirectoryW(shviDir.c_str(), nullptr);
    log::Init(shviDir + L"\\shvi.log");
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    SHVI_LOG("ScriptHook VI core, ABI %d.%d. Loaded from a mods folder by %s; waiting for the title image",
             SHVI_ABI_MAJOR, SHVI_ABI_MINOR, Narrow(std::wstring(buf, n)).c_str());

    // A runner such as larp maps the title without the Windows loader, so no module shows it; it
    // names the title on its command line, as for the runner start.
    std::optional<title::TitleFile> file;
    for (const auto& arg : title::ExeArguments(GetCommandLineW())) {
        if (!AnyProfileMatches(arg)) continue;
        if ((file = title::ReadTitleFile(arg))) break;
    }
    const title::GameImageRule rule = ModsFolderImageRule();
    std::uintptr_t base = 0, seen = 0;
    std::wstring path;
    DWORD waited = 0, seenAt = 0;
    for (; waited < kTimeoutMs; waited += kPollMs) {
        if (g_startClaimed.load(std::memory_order_acquire)) {
            SHVI_LOG("another start took over; no longer waiting for the title");
            return SHVI_E_NOT_READY;
        }
        if (auto img = title::PickGameImage(title::LoadedImages(), rule)) {
            // The loader lists a module while it still maps it: take the image once it stayed put.
            if (img->base != seen) {
                seen = img->base;
                seenAt = waited;
            } else if (waited - seenAt >= kSettleMs) {
                base = seen;
                path = TitlePathFor(*img, file);
                SHVI_LOG("title image: module %s at %p, %u MB, PDB %s", Narrow(img->name).c_str(),
                         reinterpret_cast<void*>(base), img->sizeOfImage >> 20,
                         img->pdbPath.empty() ? "(none)" : img->pdbPath.c_str());
                break;
            }
        } else if (file) {
            base = title::FindRunningTitle(*file);
            if (base) {
                path = file->path;
                SHVI_LOG("title %s mapped by the runner at %p with imports bound", Narrow(path).c_str(),
                         reinterpret_cast<void*>(base));
                break;
            }
        }
        Sleep(kPollMs);
    }
    if (!base) {
        SHVI_LOG("no title image (a module naming game_scarlett_master.pdb, or victory-image-* / darner-image-*, "
                 "of 64 MB or more) after %lu s; staying inert", waited / 1000);
        return SHVI_E_UNSUPPORTED;
    }
    SHVI_LOG("title found after %lu ms; starting as %s", waited, Narrow(path).c_str());
    *out = HostInfoFromTitle(reinterpret_cast<HMODULE>(base), path);
    out->shviDir = shviDir;
    return SHVI_OK;
}

DWORD WINAPI ModsFolderThread(LPVOID) {
    // Layers keep their mods loaded, but a FreeLibrary must never pull this code from under us.
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&ModsFolderThread), &self);
    HostInfo host;
    if (FindTitleInModsFolder(&host) != SHVI_OK) return 0;
    // On a lost race StartOnce hands back the winner's result.
    return static_cast<DWORD>(StartOnce(
        [](const void* p) { return Start(*static_cast<const HostInfo*>(p), StartKind::ModsFolder); }, &host));
}

// From DllMain: does a mods folder load us? The proxy loader (and the runner layout) load
// <dir>\shvi\ScriptHookVI.dll and call shvi_core_start; a patched VIctory loads the DLLs named in
// VICTORY_LOAD_DLLS and calls victory_on_title_mapped. Then the start comes from them.
bool LoadedFromModsFolder(HINSTANCE self) {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(self, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return false;
    std::wstring dir = ParentDir(std::wstring(buf, n));
    auto slash = dir.find_last_of(L"\\/");
    if (_wcsicmp(dir.c_str() + (slash == std::wstring::npos ? 0 : slash + 1), L"shvi") == 0) return false;
    if (DWORD len = GetEnvironmentVariableW(L"VICTORY_LOAD_DLLS", nullptr, 0)) {
        std::wstring list(len, L'\0');
        list.resize(GetEnvironmentVariableW(L"VICTORY_LOAD_DLLS", list.data(), len));
        for (auto& c : list) c = static_cast<wchar_t>(std::towlower(c));
        std::wstring name(buf, n);  // our own file name (ScriptHookVI.dll), whatever it is called
        name.erase(0, name.find_last_of(L"\\/") + 1);
        for (auto& c : name) c = static_cast<wchar_t>(std::towlower(c));
        if (list.find(name) != std::wstring::npos) return false;
    }
    return true;
}

}  // namespace
// Called by the profile on the game's script tick thread, never while a tick callback or a
// script fiber runs on it (the invoker's Begin/Push/Call state is not reentrant).
void RunBenchmarkPostPhysicsCallback() {
    const auto callback = benchmarkPostPhysics.load(std::memory_order_acquire);
    if (!callback || !g || !g->ready.Open() || !g->guard.Allowed()) return;
    if (t_inTickCallback || FiberScheduler::InScript()) return;
    struct CallbackGuard {
        CallbackGuard() { t_inTickCallback = true; }
        ~CallbackGuard() { t_inTickCallback = false; }
    } guard;
    trace::OursScope ours;
    callback();
}
}  // namespace shvi

extern "C" __declspec(dllexport) void shvi_benchmark_set_post_physics(void (*callback)()) {
    void* owner = callback ? static_cast<void*>(shvi::ModuleOf(reinterpret_cast<const void*>(callback))) : nullptr;
    shvi::benchmarkPostPhysicsOwner.store(owner, std::memory_order_release);
    shvi::benchmarkPostPhysics.store(callback, std::memory_order_release);
}

extern "C" __declspec(dllexport) int shvi_core_start() {
    return shvi::ProxyStart();
}

// Hosted start (spec §6.1): VIctory calls this once with the title image it mapped, before
// any title code runs. Nonzero = refused (VIctory logs it and runs on).
extern "C" __declspec(dllexport) int __cdecl victory_on_title_mapped(const shvi::VictoryTitleInfo* info) {
    if (int rc = shvi::ValidateTitleInfo(info); rc != SHVI_OK) return rc;
    return shvi::StartOnce(
        [](const void* p) {
            auto* i = static_cast<const shvi::VictoryTitleInfo*>(p);
            return shvi::Start(shvi::HostInfoFromTitle(static_cast<HMODULE>(i->image_base), i->exe_path),
                               shvi::StartKind::Hosted);
        },
        info);
}

extern "C" __declspec(dllexport) const shvi_api* shvi_get_api(std::uint32_t abiMajor) {
    return abiMajor == SHVI_ABI_MAJOR ? &shvi::g_api : nullptr;
}

// Mods-folder start: a layer that loads every DLL in its mods folder calls nothing of ours, so
// a thread waits for the title. Never wait here, under the loader lock.
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH && shvi::LoadedFromModsFolder(inst)) {
        if (HANDLE t = CreateThread(nullptr, 0, &shvi::ModsFolderThread, nullptr, 0, nullptr)) CloseHandle(t);
    }
    return TRUE;
}
