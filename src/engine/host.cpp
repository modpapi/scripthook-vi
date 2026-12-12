#include "host.h"
#include "game_code.h"
#include "ped_create.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#elif !defined(SHVI_PLATFORM_PS5)
#  ifndef _GNU_SOURCE
#    define _GNU_SOURCE
#  endif
#  include <dlfcn.h>
#endif

namespace shvi::engine {

namespace {
Host* g_host = nullptr;
}

void* PlatformModuleOf(void* address) {
    if (!address) return nullptr;
#if defined(_WIN32)
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCWSTR>(address), &m);
    return m;
#elif defined(SHVI_PLATFORM_PS5)
    return nullptr;  // the PS5 runtime passes its own ownerOf (it records each plugin's load range)
#else
    Dl_info info;
    if (dladdr(address, &info) && info.dli_fbase) return info.dli_fbase;
    return nullptr;
#endif
}

// The C ABI thunks. Each forwards to the one Host.
struct HostAbi {
    static Host& H() { return *g_host; }

    static void Log(const char* m) { H().Log("[plugin] %s", m ? m : "(null)"); }
    static const char* GameName() { return g_host ? H().cfg_.gameName.c_str() : ""; }
    static std::uint32_t GameBuild() { return g_host ? H().cfg_.gameBuild : 0; }
    static int IsBlocked() { return g_host && H().Blocked() ? 1 : 0; }

    static int ScriptRegister(void* module, shvi_script_fn fn, void* user) {
        if (!g_host || !fn) return SHVI_E_INVALID_ARG;
        if (H().Blocked()) return SHVI_E_BLOCKED;
        H().scheduler_.Add(H().OwnerOf(module), fn, user);
        return SHVI_OK;
    }
    static void ModuleUnregister(void* module) {
        if (g_host) H().RemoveOwner(H().OwnerOf(module));
    }
    static void ScriptWait(std::uint32_t ms) { Scheduler::Wait(ms); }

    static bool InCallback() {
        if (Scheduler::InScript() || H().inTick_) return true;
        if (!H().warnedOffThread_) {
            H().warnedOffThread_ = true;
            H().Log("native_call outside a script callback refused");
        }
        return false;
    }
    static void NativeInit(std::uint64_t hash) {
        if (g_host) H().natives_->Begin(hash);
    }
    static void NativePush64(std::uint64_t v) {
        if (g_host) H().natives_->Push(v);
    }
    static std::uint64_t* NativeCall() {
        if (!g_host) return nullptr;
        Host& h = H();
        std::memset(h.zero_, 0, sizeof(h.zero_));
        if (h.Blocked() || !InCallback()) return h.zero_;
        return h.natives_->Call();
    }
    static int NativeExists(std::uint64_t hash) { return g_host && H().natives_->Exists(hash) ? 1 : 0; }

    static std::uint64_t* GlobalPtr(std::int32_t) { return nullptr; }

    static int KeyboardRegister(shvi_keyboard_fn fn, void* user) {
        if (!g_host || !fn) return SHVI_E_INVALID_ARG;
        if (H().Blocked()) return SHVI_E_BLOCKED;
        std::lock_guard lock(H().cbMutex_);
        H().keys_.push_back({H().OwnerOf(reinterpret_cast<void*>(fn)), reinterpret_cast<void*>(fn), user});
        return SHVI_OK;
    }
    static int TickRegister(void* module, shvi_tick_fn fn, void* user) {
        if (!g_host || !fn) return SHVI_E_INVALID_ARG;
        if (H().Blocked()) return SHVI_E_BLOCKED;
        std::lock_guard lock(H().cbMutex_);
        H().ticks_.push_back({H().OwnerOf(module), reinterpret_cast<void*>(fn), user});
        return SHVI_OK;
    }

    // Not provided by the portable engine (they need a game profile): the plugin sees UNSUPPORTED/NULL
    // and gates the feature, as on a Windows build whose profile lacks the target.
    static int WorldGetAll(std::uint32_t, shvi_entity_ref*, int) { return SHVI_E_UNSUPPORTED; }
    static void* EntityPtr(const shvi_entity_ref*) { return nullptr; }
    static void* StaticPtr(std::uint32_t, std::uint32_t, std::uint32_t) { return nullptr; }
    static int PresentRegister(shvi_present_fn, void*) { return SHVI_E_UNSUPPORTED; }
    static int PresentUnregister(shvi_present_fn, void*) { return SHVI_E_INVALID_ARG; }
    static int ScriptFunctionCall(std::uint32_t program, std::uint32_t offset, const std::uint64_t* args,
                                  std::uint32_t argc, std::uint64_t* ret, std::uint32_t retc) {
        if (!g_host) return SHVI_E_NOT_READY;
        if (H().Blocked()) return SHVI_E_BLOCKED;
        return H().scripts_->CallFunction(program, offset, args, argc, ret, retc);
    }
    static int ScriptObjectPin(std::uint64_t object, std::uint64_t* pin) {
        if (!g_host) return SHVI_E_NOT_READY;
        if (H().Blocked()) return SHVI_E_BLOCKED;
        if (!object || !pin) return SHVI_E_INVALID_ARG;
        return H().scripts_->PinObject(object, pin);
    }
    static int ScriptObjectUnpin(std::uint64_t pin) {
        if (!g_host) return SHVI_E_NOT_READY;
        if (!pin) return SHVI_E_INVALID_ARG;
        return H().scripts_->UnpinObject(pin);
    }
    static int HudSubtitleShow(const char*, std::int32_t) { return SHVI_E_UNSUPPORTED; }
    static int HudSubtitleClear() { return SHVI_E_UNSUPPORTED; }
    static int HudHelpShow(const char*, std::int32_t, std::uint64_t*) { return SHVI_E_UNSUPPORTED; }
    static int HudHelpClear(std::uint64_t) { return SHVI_E_UNSUPPORTED; }
    static int ScriptContextEnter(std::uint32_t) { return SHVI_E_UNSUPPORTED; }
    static int ScriptContextLeave() { return SHVI_E_UNSUPPORTED; }
    static int ScriptNativeTask(std::uint64_t, std::uint64_t, const std::uint64_t*, std::uint32_t, std::uint64_t*) {
        return SHVI_E_UNSUPPORTED;
    }
    static int ScriptTaskIsCompleted(std::uint64_t, std::int32_t*) { return SHVI_E_UNSUPPORTED; }
    static int ScriptOwnerTick() { return SHVI_OK; }  // no game scripts here: nothing to wait for
    // ABI 1.11: no screen or input here.
    static int InputBlock(std::uint32_t) { return SHVI_E_UNSUPPORTED; }
    static int Notify(const char*, std::int32_t) { return SHVI_E_UNSUPPORTED; }
    static int TextureLoad(void*, const char*, std::uint32_t*) { return SHVI_E_UNSUPPORTED; }
    static int DrawImage(std::uint32_t, float, float, float, float, std::uint32_t) { return SHVI_E_UNSUPPORTED; }
    // ABI 1.13: the platform's game image, when it gave one (HostConfig::gameImage).
    static void* GameImage(std::size_t* size) {
        if (size) *size = 0;
        if (!g_host || H().Blocked() || !H().cfg_.gameImage) return nullptr;
        std::size_t n = 0;
        void* base = H().cfg_.gameImage(&n);
        if (!base) return nullptr;
        if (size) *size = n;
        return base;
    }
    // ABI 1.14: a pattern in the platform's game image. The portable engine knows no sections, so it scans
    // the whole image; a platform that maps more than code there gives a narrower image.
    static void* GameFind(const char* pattern, std::uint32_t* matches) {
        if (matches) *matches = 0;
        std::size_t size = 0;
        const auto* base = static_cast<const std::uint8_t*>(GameImage(&size));
        gamecode::Pattern p;
        if (!base || !gamecode::Parse(pattern, &p)) return nullptr;
        std::uint32_t count = 0;
        const std::uint8_t* first = nullptr;
        gamecode::Scan(p, base, size, gamecode::kMatchLimit, &count, &first);
        if (matches) *matches = count;
        return count == 1 ? const_cast<std::uint8_t*>(first) : nullptr;
    }
    // ABI 1.14: a call on the script thread. The script heap is the script backend's.
    static int GameCall(void* function, std::uint32_t flags, const std::uint64_t* args, std::uint32_t argc,
                        std::uint64_t* ret) {
        if (!g_host) return SHVI_E_NOT_READY;
        if (!function || (argc && !args) || argc > SHVI_CALL_MAX_ARGS || (flags & ~SHVI_CALL_SCRIPT_HEAP))
            return SHVI_E_INVALID_ARG;
        if (H().Blocked()) return SHVI_E_BLOCKED;
        if (!(Scheduler::InScript() || H().inTick_)) return SHVI_E_NOT_READY;
        struct Job {
            void* fn;
            const std::uint64_t* args;
            std::uint32_t argc;
            std::uint64_t result;
        } job{function, args, argc, 0};
        auto run = [](void* p) {
            auto* j = static_cast<Job*>(p);
            j->result = gamecode::Call(j->fn, j->args, j->argc);
        };
        if (flags & SHVI_CALL_SCRIPT_HEAP) {
            const int rc = H().scripts_->RunInScriptHeap(run, &job);
            if (rc != SHVI_OK) return rc;
        } else {
            run(&job);
        }
        if (ret) *ret = job.result;
        return SHVI_OK;
    }
    // ABI 1.14: the portable engine cannot rewrite code (the simulator has no game, the PS5 runtime no hook yet).
    static int GameHook(void*, void*, void*, void**) { return SHVI_E_UNSUPPORTED; }
    static int GameUnhook(void*) { return SHVI_E_UNSUPPORTED; }
    // ABI 1.12: create a ped through the script backend.
    static int PedCreate(std::uint64_t model, float x, float y, float z, float heading, std::uint32_t timeoutMs,
                         shvi_entity_ref* out) {
        if (!g_host) return SHVI_E_NOT_READY;
        Host& h = H();
        if (h.Blocked()) return SHVI_E_BLOCKED;
        if (!h.scripts_->SupportsPedCreate()) {  // no game to create a ped in (sim, null backend)
            if (!out || !model) return SHVI_E_INVALID_ARG;
            return SHVI_E_UNSUPPORTED;
        }

        pedcreate::Ops ops;
        ops.blocked = [] { return H().Blocked(); };
        ops.inFiber = [] { return Scheduler::InScript(); };
        ops.supported = [&h] { return h.scripts_->SupportsPedCreate(); };
        ops.ownerTick = [&h] { return h.scripts_->OwnerTick(); };
        ops.start = [&h](std::uint64_t m, float px, float py, float pz, float hd, std::uint64_t* task) {
            return h.scripts_->PedCreateStart(m, px, py, pz, hd, task);
        };
        ops.pin = [&h](std::uint64_t task, std::uint64_t* pin) { return h.scripts_->PinObject(task, pin); };
        ops.unpin = [&h](std::uint64_t pin) { return h.scripts_->UnpinObject(pin); };
        ops.isCompleted = [&h](std::uint64_t task, std::int32_t* done) {
            return h.scripts_->TaskIsCompleted(task, done);
        };
        ops.readTask = [&h](std::uint64_t task, std::int32_t* status, std::uint64_t ref[2]) {
            return h.scripts_->ReadCreationTask(task, status, ref);
        };
        ops.setVisible = [&h](const std::uint64_t ref[2]) {
            if (!h.natives_ || !h.natives_->Exists(shvi_engine_hash("SET_ENTITY_VISIBLE"))) return;
            h.natives_->Begin(shvi_engine_hash("SET_ENTITY_VISIBLE"));
            h.natives_->Push(ref[0]);
            h.natives_->Push(ref[1]);
            h.natives_->Push(1);
            h.natives_->Call();
        };
        ops.wait = [](std::uint32_t ms) { Scheduler::Wait(ms); };
        ops.nowMs = [&h]() -> std::uint64_t {
            if (h.cfg_.clock) return h.cfg_.clock();
#if defined(_WIN32)
            return GetTickCount64();
#else
            return 0;
#endif
        };
        ops.log = [&h](const std::string& m) { h.Log("%s", m.c_str()); };
        return pedcreate::Run(ops, model, x, y, z, heading, timeoutMs, out);
    }
};

Host::Host(HostConfig cfg)
    : cfg_(std::move(cfg)),
      natives_(cfg_.natives ? cfg_.natives : &nullNatives_),
      scripts_(cfg_.scripts ? cfg_.scripts : &nullScripts_),
      scheduler_(cfg_.clock) {
    g_host = this;
    api_.size = sizeof(shvi_api);
    api_.abi_major = SHVI_ABI_MAJOR;
    api_.abi_minor = SHVI_ABI_MINOR;
    api_.log = &HostAbi::Log;
    api_.game_name = &HostAbi::GameName;
    api_.game_build = &HostAbi::GameBuild;
    api_.is_blocked = &HostAbi::IsBlocked;
    api_.script_register = &HostAbi::ScriptRegister;
    api_.module_unregister = &HostAbi::ModuleUnregister;
    api_.script_wait = &HostAbi::ScriptWait;
    api_.native_init = &HostAbi::NativeInit;
    api_.native_push64 = &HostAbi::NativePush64;
    api_.native_call = &HostAbi::NativeCall;
    api_.global_ptr = &HostAbi::GlobalPtr;
    api_.keyboard_register = &HostAbi::KeyboardRegister;
    api_.tick_register = &HostAbi::TickRegister;
    api_.world_get_all = &HostAbi::WorldGetAll;
    api_.entity_ptr = &HostAbi::EntityPtr;
    api_.static_ptr = &HostAbi::StaticPtr;
    api_.present_register = &HostAbi::PresentRegister;
    api_.present_unregister = &HostAbi::PresentUnregister;
    api_.native_exists = &HostAbi::NativeExists;
    api_.script_function_call = &HostAbi::ScriptFunctionCall;
    api_.script_object_pin = &HostAbi::ScriptObjectPin;
    api_.script_object_unpin = &HostAbi::ScriptObjectUnpin;
    api_.hud_subtitle_show = &HostAbi::HudSubtitleShow;
    api_.hud_subtitle_clear = &HostAbi::HudSubtitleClear;
    api_.hud_help_show = &HostAbi::HudHelpShow;
    api_.hud_help_clear = &HostAbi::HudHelpClear;
    api_.script_context_enter = &HostAbi::ScriptContextEnter;
    api_.script_context_leave = &HostAbi::ScriptContextLeave;
    api_.script_native_task = &HostAbi::ScriptNativeTask;
    api_.script_task_is_completed = &HostAbi::ScriptTaskIsCompleted;
    api_.script_owner_tick = &HostAbi::ScriptOwnerTick;
    api_.input_block = &HostAbi::InputBlock;
    api_.notify = &HostAbi::Notify;
    api_.texture_load = &HostAbi::TextureLoad;
    api_.draw_image = &HostAbi::DrawImage;
    api_.ped_create = &HostAbi::PedCreate;
    api_.game_image = &HostAbi::GameImage;
    api_.game_find = &HostAbi::GameFind;
    api_.game_call = &HostAbi::GameCall;
    api_.game_hook = &HostAbi::GameHook;
    api_.game_unhook = &HostAbi::GameUnhook;
}

Host::~Host() {
    if (g_host == this) g_host = nullptr;
}

Host* Host::Current() { return g_host; }

void Host::Log(const char* fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (cfg_.log) cfg_.log(line);
    else std::fprintf(stderr, "%s\n", line);
}

void* Host::OwnerOf(void* address) const {
    if (loadingOwner_) return loadingOwner_;
    void* m = cfg_.ownerOf ? cfg_.ownerOf(address) : PlatformModuleOf(address);
    return m ? m : address;
}

void Host::Frame() {
    if (Blocked()) return;
    std::vector<Callback> ticks;
    {
        std::lock_guard lock(cbMutex_);
        ticks = ticks_;
    }
    inTick_ = true;
    for (auto& t : ticks) reinterpret_cast<shvi_tick_fn>(t.fn)(t.user);
    inTick_ = false;
    scheduler_.Tick();
}

void Host::Key(std::uint32_t vk, bool down) {
    if (Blocked()) return;
    std::vector<Callback> keys;
    {
        std::lock_guard lock(cbMutex_);
        keys = keys_;
    }
    for (auto& k : keys) reinterpret_cast<shvi_keyboard_fn>(k.fn)(vk, down ? 1 : 0, k.user);
}

void Host::Block(const char* why) {
    if (blocked_.exchange(true)) return;
    Log("online guard latched: %s; every script is stopped for this session", why ? why : "?");
    scheduler_.KillAll();
    std::lock_guard lock(cbMutex_);
    ticks_.clear();
    keys_.clear();
}

void Host::RemoveOwner(void* owner) {
    scheduler_.RemoveOwner(owner);
    std::lock_guard lock(cbMutex_);
    auto gone = [owner](const Callback& c) { return c.owner == owner; };
    ticks_.erase(std::remove_if(ticks_.begin(), ticks_.end(), gone), ticks_.end());
    keys_.erase(std::remove_if(keys_.begin(), keys_.end(), gone), keys_.end());
}

}  // namespace shvi::engine
