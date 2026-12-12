// The game-code functions for Lua and JavaScript scripts. They sit on the plugin API's game_find, game_call and
// game_hook (ABI 1.14). An interpreter cannot run on the game's own threads, so a hook made here is not a script
// function: it is a small native detour that notes each call (and can answer it with a fixed value), and the script
// reads the notes from its own thread.
#include "code_api.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <utility>

#if defined(_MSC_VER)
#  include <excpt.h>
#endif

namespace shvi::script::code {

namespace {

bool Need(const Args& a, std::size_t n, const char* fn, std::string& err) {
    if (a.size() >= n) return true;
    err = std::string(fn) + ": expected at least " + std::to_string(n) + " arguments";
    return false;
}

std::uint64_t U64(const Value& v) { return static_cast<std::uint64_t>(v.AsInt()); }
void* Ptr(const Value& v) { return reinterpret_cast<void*>(static_cast<std::uintptr_t>(U64(v))); }
Value Addr(const void* p) { return Value::Int(static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(p))); }

const char* StatusText(int rc) {
    switch (rc) {
        case SHVI_E_INVALID_ARG: return "invalid argument";
        case SHVI_E_NOT_READY: return "not on the script thread";
        case SHVI_E_BLOCKED: return "blocked by the online guard";
        case SHVI_E_UNSUPPORTED: return "not supported by this host or game build";
        default: return "failed";
    }
}

// A copy that reports a bad address instead of ending the game (Windows; elsewhere the address is trusted).
bool Copy(void* to, const void* from, std::size_t n) {
#if defined(_MSC_VER)
    __try {
        std::memcpy(to, from, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    std::memcpy(to, from, n);
    return true;
#endif
}

bool Call(Env& e, const Args& a, Args& out, std::string& err, std::uint32_t flags, const char* fn) {
    if (!Need(a, 1, fn, err)) return false;
    if (a.size() - 1 > SHVI_CALL_MAX_ARGS) { err = std::string(fn) + ": at most 12 arguments"; return false; }
    if (!SHVI_API_HAS(e.api, game_call) || !e.api->game_call) { err = std::string(fn) + ": needs ScriptHook VI with ABI 1.14"; return false; }
    std::uint64_t args[SHVI_CALL_MAX_ARGS] = {};
    for (std::size_t i = 1; i < a.size(); ++i) args[i - 1] = U64(a[i]);
    std::uint64_t ret = 0;
    const int rc = e.api->game_call(Ptr(a[0]), flags, args, static_cast<std::uint32_t>(a.size() - 1), &ret);
    if (rc != SHVI_OK) { err = std::string(fn) + ": " + StatusText(rc); return false; }
    out.push_back(Value::Int(static_cast<std::int64_t>(ret)));
    return true;
}

// ---------------------------------------------------------------- hooks
constexpr int kSlots = 16;
constexpr std::size_t kNoted = 6, kKept = 256;

struct Slot {
    void* target = nullptr;                 // guarded by g_slotsMu
    void* original = nullptr;               // written by game_hook before the detour can run
    std::atomic<bool> answer{false};        // true: the game's function is not run, `value` is returned
    std::atomic<std::uint64_t> value{0};
    std::mutex mu;
    std::deque<std::array<std::uint64_t, kNoted>> calls;
    std::uint64_t dropped = 0;
};
Slot g_slots[kSlots];
std::mutex g_slotsMu;

using Fn12 = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                               std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);

// Integer arguments only: the first six are noted, twelve are passed on (in both x64 conventions the caller owns
// the argument area, so passing more than the function takes is harmless).
template <int N>
std::uint64_t Detour(std::uint64_t a0, std::uint64_t a1, std::uint64_t a2, std::uint64_t a3, std::uint64_t a4, std::uint64_t a5,
                     std::uint64_t a6, std::uint64_t a7, std::uint64_t a8, std::uint64_t a9, std::uint64_t a10, std::uint64_t a11) {
    Slot& s = g_slots[N];
    {
        std::lock_guard<std::mutex> lock(s.mu);
        if (s.calls.size() >= kKept) { s.calls.pop_front(); ++s.dropped; }
        s.calls.push_back({a0, a1, a2, a3, a4, a5});
    }
    if (s.answer.load(std::memory_order_acquire)) return s.value.load(std::memory_order_relaxed);
    return reinterpret_cast<Fn12>(s.original)(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);
}
template <int... N>
constexpr std::array<Fn12, sizeof...(N)> Detours(std::integer_sequence<int, N...>) { return {&Detour<N>...}; }
const std::array<Fn12, kSlots> kDetours = Detours(std::make_integer_sequence<int, kSlots>{});

Slot* SlotOf(void* target) {  // g_slotsMu held
    for (Slot& s : g_slots)
        if (s.target == target) return &s;
    return nullptr;
}

}  // namespace

bool GameImage(Env& e, const Args&, Args& out, std::string&) {
    std::size_t size = 0;
    void* base = SHVI_API_HAS(e.api, game_image) && e.api->game_image ? e.api->game_image(&size) : nullptr;
    out.push_back(Addr(base));
    out.push_back(Value::Int(static_cast<std::int64_t>(size)));
    return true;
}

bool GameFind(Env& e, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "GameFind", err)) return false;
    std::uint32_t matches = 0;
    void* at = SHVI_API_HAS(e.api, game_find) && e.api->game_find ? e.api->game_find(a[0].s.c_str(), &matches) : nullptr;
    out.push_back(Addr(at));
    out.push_back(Value::Int(matches));
    return true;
}

bool GameRelative(Env&, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "GameRelative", err)) return false;
    const std::uint64_t operand = U64(a[0]);
    std::int32_t rel = 0;
    if (!operand) { out.push_back(Value::Int(0)); return true; }
    if (!Copy(&rel, Ptr(a[0]), sizeof(rel))) { err = "GameRelative: the address is not readable"; return false; }
    const std::int64_t after = a.size() > 1 ? a[1].AsInt() : 0;
    out.push_back(Value::Int(static_cast<std::int64_t>(operand) + 4 + after + rel));
    return true;
}

bool GameCall(Env& e, const Args& a, Args& out, std::string& err) { return Call(e, a, out, err, 0, "GameCall"); }
bool GameCallInScriptHeap(Env& e, const Args& a, Args& out, std::string& err) {
    return Call(e, a, out, err, SHVI_CALL_SCRIPT_HEAP, "GameCallInScriptHeap");
}

bool GameHook(Env& e, const Args& a, Args&, std::string& err) {
    if (!Need(a, 1, "GameHook", err)) return false;
    void* target = Ptr(a[0]);
    if (!target) { err = "GameHook: no address"; return false; }
    if (!SHVI_API_HAS(e.api, game_unhook) || !e.api->game_hook) { err = "GameHook: needs ScriptHook VI with ABI 1.14"; return false; }
    std::lock_guard<std::mutex> lock(g_slotsMu);
    if (Slot* have = SlotOf(target)) {  // a reloaded script hooks again: start from a clean slate
        have->answer.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> q(have->mu);
        have->calls.clear();
        have->dropped = 0;
        return true;
    }
    for (int i = 0; i < kSlots; ++i) {
        Slot& s = g_slots[i];
        if (s.target) continue;
        s.answer.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> q(s.mu);
            s.calls.clear();
            s.dropped = 0;
        }
        const int rc = e.api->game_hook(SHVI_THIS_MODULE, target, reinterpret_cast<void*>(kDetours[static_cast<std::size_t>(i)]), &s.original);
        if (rc != SHVI_OK) { err = std::string("GameHook: ") + StatusText(rc); return false; }
        s.target = target;
        return true;
    }
    err = "GameHook: every hook slot is in use (16)";
    return false;
}

// The calls since the last read, oldest first: a list of {a1 .. a6}. A second result says how many older calls were
// dropped because the script did not read in time.
bool GameHookCalls(Env&, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "GameHookCalls", err)) return false;
    std::lock_guard<std::mutex> lock(g_slotsMu);
    Slot* s = SlotOf(Ptr(a[0]));
    if (!s) { err = "GameHookCalls: no hook on that address"; return false; }
    std::vector<Value> calls;
    std::uint64_t dropped = 0;
    {
        std::lock_guard<std::mutex> q(s->mu);
        calls.reserve(s->calls.size());
        for (const auto& c : s->calls) {
            std::vector<Value> args;
            args.reserve(kNoted);
            for (std::uint64_t v : c) args.push_back(Value::Int(static_cast<std::int64_t>(v)));
            calls.push_back(Value::List(std::move(args)));
        }
        s->calls.clear();
        dropped = s->dropped;
        s->dropped = 0;
    }
    out.push_back(Value::List(std::move(calls)));
    out.push_back(Value::Int(static_cast<std::int64_t>(dropped)));
    return true;
}

// GameHookReturn(target, value): the game's function no longer runs and every call returns `value`.
// GameHookReturn(target): the game's function runs again.
bool GameHookReturn(Env&, const Args& a, Args&, std::string& err) {
    if (!Need(a, 1, "GameHookReturn", err)) return false;
    std::lock_guard<std::mutex> lock(g_slotsMu);
    Slot* s = SlotOf(Ptr(a[0]));
    if (!s) { err = "GameHookReturn: no hook on that address"; return false; }
    if (a.size() > 1 && a[1].kind != Value::Kind::Nil) {
        s->value.store(U64(a[1]), std::memory_order_relaxed);
        s->answer.store(true, std::memory_order_release);
    } else {
        s->answer.store(false, std::memory_order_release);
    }
    return true;
}

bool GameUnhook(Env& e, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "GameUnhook", err)) return false;
    std::lock_guard<std::mutex> lock(g_slotsMu);
    Slot* s = SlotOf(Ptr(a[0]));
    if (s) {
        e.api->game_unhook(s->target);
        s->target = nullptr;  // `original` stays: a call already in the detour still needs it
    }
    out.push_back(Value::Bool(s != nullptr));
    return true;
}

void RemoveAllHooks(const shvi_api* api) {
    std::lock_guard<std::mutex> lock(g_slotsMu);
    for (Slot& s : g_slots) {
        if (!s.target) continue;
        if (SHVI_API_HAS(api, game_unhook) && api->game_unhook) api->game_unhook(s.target);
        s.target = nullptr;
    }
}

// InvokeNative(id, cells...): a native by its 64-bit id with raw argument cells; returns its first result cell.
bool InvokeNative(Env& e, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "InvokeNative", err)) return false;
    const std::uint64_t hash = U64(a[0]);
    if (e.api->native_exists && !e.api->native_exists(hash)) { out.push_back(Value::Int(0)); return true; }
    e.api->native_init(hash);
    for (std::size_t i = 1; i < a.size(); ++i) {
        if (a[i].kind == Value::Kind::Float) e.api->native_push64(shvi_f2u(static_cast<float>(a[i].f)));
        else e.api->native_push64(U64(a[i]));
    }
    const std::uint64_t* r = e.api->native_call();
    out.push_back(Value::Int(r ? static_cast<std::int64_t>(r[0]) : 0));
    return true;
}

// ---------------------------------------------------------------- memory
bool MemoryRead(Env&, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "MemoryRead", err)) return false;
    const std::int64_t size = a.size() > 1 ? a[1].AsInt() : 8;
    if (size != 1 && size != 2 && size != 4 && size != 8) { err = "MemoryRead: size is 1, 2, 4 or 8"; return false; }
    std::uint64_t v = 0;
    if (!Copy(&v, Ptr(a[0]), static_cast<std::size_t>(size))) { err = "MemoryRead: the address is not readable"; return false; }
    out.push_back(Value::Int(static_cast<std::int64_t>(v)));
    return true;
}

bool MemoryWrite(Env&, const Args& a, Args&, std::string& err) {
    if (!Need(a, 2, "MemoryWrite", err)) return false;
    const std::int64_t size = a.size() > 2 ? a[2].AsInt() : 8;
    if (size != 1 && size != 2 && size != 4 && size != 8) { err = "MemoryWrite: size is 1, 2, 4 or 8"; return false; }
    const std::uint64_t v = U64(a[1]);
    if (!Copy(Ptr(a[0]), &v, static_cast<std::size_t>(size))) { err = "MemoryWrite: the address is not writable"; return false; }
    return true;
}

bool MemoryReadFloat(Env&, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "MemoryReadFloat", err)) return false;
    float f = 0;
    if (!Copy(&f, Ptr(a[0]), sizeof(f))) { err = "MemoryReadFloat: the address is not readable"; return false; }
    out.push_back(Value::Float(f));
    return true;
}

bool MemoryWriteFloat(Env&, const Args& a, Args&, std::string& err) {
    if (!Need(a, 2, "MemoryWriteFloat", err)) return false;
    const float f = static_cast<float>(a[1].AsFloat());
    if (!Copy(Ptr(a[0]), &f, sizeof(f))) { err = "MemoryWriteFloat: the address is not writable"; return false; }
    return true;
}

bool MemoryReadString(Env&, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "MemoryReadString", err)) return false;
    const std::int64_t max = a.size() > 1 ? a[1].AsInt() : 512;
    std::string text;
    const char* p = static_cast<const char*>(Ptr(a[0]));
    for (std::int64_t i = 0; p && i < max; ++i) {
        char c = 0;
        if (!Copy(&c, p + i, 1)) { err = "MemoryReadString: the address is not readable"; return false; }
        if (!c) break;
        text.push_back(c);
    }
    out.push_back(Value::Str(std::move(text)));
    return true;
}

bool MemoryAlloc(Env&, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "MemoryAlloc", err)) return false;
    const std::int64_t size = a[0].AsInt();
    if (size <= 0 || size > (64ll << 20)) { err = "MemoryAlloc: size is 1 to 64 MiB"; return false; }
    out.push_back(Addr(std::calloc(1, static_cast<std::size_t>(size))));
    return true;
}

bool MemoryAllocString(Env&, const Args& a, Args& out, std::string& err) {
    if (!Need(a, 1, "MemoryAllocString", err)) return false;
    char* p = static_cast<char*>(std::calloc(1, a[0].s.size() + 1));
    if (p) std::memcpy(p, a[0].s.data(), a[0].s.size());
    out.push_back(Addr(p));
    return true;
}

bool MemoryFree(Env&, const Args& a, Args&, std::string&) {
    if (!a.empty()) std::free(Ptr(a[0]));
    return true;
}

}  // namespace shvi::script::code
