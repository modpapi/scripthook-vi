// GENERIC. See trace.h.
#include "trace.h"

#include "console_args.h"
#include "log.h"
#include "native_context.h"

#include <windows.h>
#include <tlhelp32.h>

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <share.h>
#include <unordered_map>
#include <unordered_set>

namespace shvi::trace {

namespace {

thread_local int t_ours = 0;

enum Mode : int { kOff, kTrace, kCount, kFind };
std::atomic<int> g_mode{kOff};

constexpr std::uint32_t kMaxCells = 32;  // argument cells copied and shown per call
constexpr std::size_t kStubBytes = 32, kStubChunk = 64 * 1024;

// One traced handler. Never freed: a game thread may still be in its stub or in Entry.
struct Slot {
    std::uint64_t id = 0;
    std::string name;
    std::vector<std::string> params;
    std::string ret;
    void* target = nullptr;
    rage::ViNativeHandler orig = nullptr;
    bool on = false;  // control thread only
    // The fallback detour (OwnDetourLength) instead of MinHook's: the patch and the bytes it covers.
    bool own = false;
    std::size_t ownLen = 0;
    std::uint8_t ownPatch[32] = {}, ownSaved[32] = {};
    std::atomic<std::uint64_t> calls{0};
    std::atomic<int> logged{0};
    std::mutex seenMu;
    std::unordered_set<std::uint64_t> seen;
};

std::unordered_map<void*, Slot*> g_slots;  // by handler; control thread only
std::vector<std::uint8_t*> g_stubChunks;
std::size_t g_stubUsed = kStubChunk;        // a new chunk on first use

Options g_opts;  // set by Configure before any detour is on
std::mutex g_fileMu;
std::FILE* g_file = nullptr;

// trace find: the watched values, sorted. Replaced only while no detour is on; the old ones are kept
// (an Entry that read the pointer before untrace may still be using them).
std::atomic<const std::vector<std::uint32_t>*> g_find{nullptr};
std::atomic<int> g_findLines{0};

ULONGLONG g_countStart = 0, g_countEnd = 0;

std::atomic<std::uint64_t> g_calls{0}, g_ours{0}, g_lines{0};
std::atomic<std::size_t> g_hooked{0};

void WriteLine(const std::string& s) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::lock_guard<std::mutex> lock(g_fileMu);
    if (!g_file) {
        if (g_opts.logPath.empty()) return;
        g_file = _wfsopen(g_opts.logPath.c_str(), L"a", _SH_DENYNO);
        if (!g_file) return;
    }
    std::fprintf(g_file, "[%02d:%02d:%02d.%03d] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, s.c_str());
    std::fflush(g_file);
    g_lines.fetch_add(1, std::memory_order_relaxed);
}

std::string NameOf(const Slot* s) {
    if (!s->name.empty()) return s->name;
    char b[24];
    std::snprintf(b, sizeof b, "_0x%016llX", static_cast<unsigned long long>(s->id));
    return b;
}

std::uint64_t Fnv(const std::uint64_t* a, std::uint32_t n, const std::uint64_t* r, std::uint32_t rn) {
    std::uint64_t h = 1469598103934665603ull;
    auto mix = [&](std::uint64_t v) {
        for (int i = 0; i < 8; ++i, v >>= 8) h = (h ^ (v & 0xFF)) * 1099511628211ull;
    };
    for (std::uint32_t i = 0; i < n; ++i) mix(a[i]);
    mix(0xFEEDull);  // arguments and results apart
    for (std::uint32_t i = 0; i < rn; ++i) mix(r[i]);
    return h;
}

// False when this call (by its hash) was logged already, or the native's memory of calls is full.
bool FirstTime(Slot* s, std::uint64_t h) {
    std::lock_guard<std::mutex> lock(s->seenMu);
    if (s->seen.size() >= kMaxSeen) return false;
    return s->seen.insert(h).second;
}

std::string Caller() {
    if (!g_opts.caller) return {};
    std::string c = g_opts.caller();
    return c.empty() ? c : c + "  ";
}

std::string Call(const Slot* s, const std::uint64_t* args, std::uint32_t n, const std::uint64_t* ret, std::uint32_t rn) {
    std::string line = NameOf(s) + "(" + console::FormatCells(s->params, args, n, g_opts.probe) + ")";
    if (rn) {
        const int want = console::ResultCells(s->ret);
        line += " -> " + (want == static_cast<int>(rn) ? console::FormatResult(s->ret, ret, g_opts.probe)
                                                       : console::FormatCells({}, ret, rn, g_opts.probe));
    }
    return line;
}

// Trace: each distinct call (arguments and results) once, up to kMaxLinesPerNative per native.
void LogCall(Slot* s, const std::uint64_t* args, std::uint32_t n, const std::uint64_t* ret, std::uint32_t rn) {
    if (!FirstTime(s, Fnv(args, n, ret, rn))) return;
    const int k = s->logged.fetch_add(1) + 1;
    if (k > kMaxLinesPerNative) return;
    std::string line = Caller() + Call(s, args, n, ret, rn);
    if (k == kMaxLinesPerNative) line += "  [no more distinct calls logged for this native]";
    WriteLine(line);
}

// Find: a call with a watched value in the low 32 bits of an argument or result cell, once per
// distinct argument list per native.
void FindCall(Slot* s, const std::uint64_t* args, std::uint32_t n, const std::uint64_t* ret, std::uint32_t rn) {
    const std::vector<std::uint32_t>* v = g_find.load(std::memory_order_acquire);
    if (!v || g_findLines.load(std::memory_order_relaxed) >= kMaxFindLines) return;
    auto hit = [&](std::uint64_t c) { return std::binary_search(v->begin(), v->end(), static_cast<std::uint32_t>(c)); };
    std::string why;
    for (std::uint32_t i = 0; i < n; ++i)
        if (hit(args[i])) why += " arg" + std::to_string(i);
    for (std::uint32_t i = 0; i < rn; ++i)
        if (hit(ret[i])) why += i ? " ret" + std::to_string(i) : std::string(" ret");
    if (why.empty() || !FirstTime(s, Fnv(args, n, nullptr, 0))) return;
    if (g_findLines.fetch_add(1) >= kMaxFindLines) return;
    WriteLine("find" + why + "  " + Caller() + Call(s, args, n, ret, rn));
}

// No C++ objects in these: __try can't coexist with unwinding in one frame.
bool SehCopy(std::uint64_t* out, const std::uint64_t* in, std::uint32_t n) {
    __try {
        if (n) std::memcpy(out, in, n * sizeof(std::uint64_t));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void SehReport(void (*fn)(Slot*, const std::uint64_t*, std::uint32_t, const std::uint64_t*, std::uint32_t), Slot* s,
               const std::uint64_t* args, std::uint32_t n, const std::uint64_t* retPtr, std::uint32_t retCount) {
    __try {
        std::uint64_t ret[kMaxCells];
        std::uint32_t rn = retPtr ? (retCount < kMaxCells ? retCount : kMaxCells) : 0;
        if (rn) std::memcpy(ret, retPtr, rn * sizeof(std::uint64_t));
        fn(s, args, n, ret, rn);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Every traced handler's stub jumps here with its slot in rdx.
void Entry(rage::ViNativeContext* ctx, Slot* s) {
    if (t_ours > 0) {
        g_ours.fetch_add(1, std::memory_order_relaxed);
        return s->orig(ctx);
    }
    const int mode = g_mode.load(std::memory_order_relaxed);
    // A negative count asks the handler for its id (vi_script.h HandlerId): not a call.
    if (mode == kOff || static_cast<std::int32_t>(ctx->argCount) < 0) return s->orig(ctx);
    if (mode == kCount) {
        s->orig(ctx);
        s->calls.fetch_add(1, std::memory_order_relaxed);
        g_calls.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    std::uint64_t args[kMaxCells];
    const std::uint32_t n = ctx->argCount < kMaxCells ? ctx->argCount : kMaxCells;
    const bool copied = SehCopy(args, ctx->args, n);  // the result may overwrite the argument cells
    s->orig(ctx);
    s->calls.fetch_add(1, std::memory_order_relaxed);
    g_calls.fetch_add(1, std::memory_order_relaxed);
    if (!copied) return;
    if (mode == kFind) SehReport(&FindCall, s, args, n, ctx->ret, ctx->retCount);
    else if (s->logged.load(std::memory_order_relaxed) < kMaxLinesPerNative)
        SehReport(&LogCall, s, args, n, ctx->ret, ctx->retCount);
}

// Executable bytes for stubs and fallback trampolines, never freed. Written while other threads may run
// earlier ones in the same chunk: RWX.
std::uint8_t* AllocCode(std::size_t n) {
    n = (n + 15) & ~std::size_t{15};
    if (g_stubUsed + n > kStubChunk) {
        auto* chunk = static_cast<std::uint8_t*>(
            VirtualAlloc(nullptr, kStubChunk, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!chunk) return nullptr;
        g_stubChunks.push_back(chunk);
        g_stubUsed = 0;
    }
    std::uint8_t* t = g_stubChunks.back() + g_stubUsed;
    g_stubUsed += n;
    return t;
}

// FF 25 00000000 <address>: jmp [rip+0], 14 bytes, reaches anywhere.
void WriteAbsJump(std::uint8_t* at, const void* to) {
    at[0] = 0xFF, at[1] = 0x25;
    std::memset(at + 2, 0, 4);
    std::memcpy(at + 6, &to, 8);
}

void* MakeStub(Slot* s) {
    std::uint8_t* t = AllocCode(kStubBytes);
    if (!t) return nullptr;
    void* entry = reinterpret_cast<void*>(&Entry);
    t[0] = 0x48, t[1] = 0xBA;  // mov rdx, slot
    std::memcpy(t + 2, &s, 8);
    t[10] = 0x48, t[11] = 0xB8;  // mov rax, Entry
    std::memcpy(t + 12, &entry, 8);
    t[20] = 0xFF, t[21] = 0xE0;  // jmp rax
    std::memset(t + 22, 0xCC, kStubBytes - 22);
    FlushInstructionCache(GetCurrentProcess(), t, kStubBytes);
    return t;
}

bool MinHookReady() {
    MH_STATUS st = MH_Initialize();
    return st == MH_OK || st == MH_ERROR_ALREADY_INITIALIZED;
}

// No C++ objects in here: __try can't coexist with unwinding in one frame.
bool SehBytes(void* out, const void* in, std::size_t n) {
    __try {
        std::memcpy(out, in, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The fallback detour of a handler MinHook could not take: a trampoline holding the copied prologue and
// a jump back, and the patch that jumps to the stub (written by ApplyOwn).
bool CreateOwn(Slot* s, void* stub) {
    std::uint8_t code[32];
    if (!stub || !SehBytes(code, s->target, sizeof code)) return false;
    const std::size_t len = OwnDetourLength(code, sizeof code);
    if (!len || len > sizeof s->ownPatch) return false;
    std::uint8_t* tramp = AllocCode(len + kOwnPatchBytes);
    if (!tramp) return false;
    std::memcpy(tramp, code, len);
    WriteAbsJump(tramp + len, static_cast<std::uint8_t*>(s->target) + len);
    FlushInstructionCache(GetCurrentProcess(), tramp, len + kOwnPatchBytes);
    std::memcpy(s->ownSaved, code, len);
    WriteAbsJump(s->ownPatch, stub);
    std::memset(s->ownPatch + kOwnPatchBytes, 0xCC, len - kOwnPatchBytes);  // never run: threads are moved off
    s->own = true;
    s->ownLen = len;
    s->orig = reinterpret_cast<rage::ViNativeHandler>(tramp);
    return true;
}

void ApplyOwn(const std::vector<Slot*>& slots, bool enable);

// The slot of a handler with its detour created (not enabled), or null when it can't be detoured
// (already detoured by the hook itself, or a prologue neither MinHook nor the fallback can move).
Slot* SlotOf(const Target& t) {
    if (!t.handler) return nullptr;
    if (auto it = g_slots.find(t.handler); it != g_slots.end()) return it->second;
    auto* s = new Slot;
    s->id = t.id;
    if (t.entry) {
        s->name = t.entry->name;
        s->params = console::EffectiveParams(*t.entry);
        s->ret = t.entry->ret;
    }
    s->target = t.handler;
    void* stub = MakeStub(s);
    void* tramp = nullptr;
    const MH_STATUS st = stub ? MH_CreateHook(t.handler, stub, &tramp) : MH_ERROR_MEMORY_ALLOC;
    if (st == MH_OK) {
        s->orig = reinterpret_cast<rage::ViNativeHandler>(tramp);
    } else if (st != MH_ERROR_UNSUPPORTED_FUNCTION || !CreateOwn(s, stub)) {
        delete s;  // its stub, if any, is never jumped to
        return nullptr;
    }
    g_slots.emplace(t.handler, s);
    return s;
}

// Switches fallback detours on or off. Every other thread is suspended meanwhile, and one that stands
// on the bytes being replaced moves to the same instruction in the copy (the copy is byte for byte).
void ApplyOwn(const std::vector<Slot*>& slots, bool enable) {
    if (slots.empty()) return;
    // Thread ids first: nothing may allocate once a thread is suspended (it could hold the heap lock).
    std::vector<DWORD> ids;
    if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{};
        te.dwSize = sizeof te;
        for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te))
            if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != GetCurrentThreadId())
                ids.push_back(te.th32ThreadID);
        CloseHandle(snap);
    }
    std::vector<HANDLE> frozen;
    frozen.reserve(ids.size());
    for (DWORD id : ids) {
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, id);
        if (!h) continue;
        if (SuspendThread(h) == static_cast<DWORD>(-1)) {
            CloseHandle(h);
            continue;
        }
        frozen.push_back(h);  // within the reserved capacity: no allocation
    }
    for (HANDLE h : frozen) {
        CONTEXT c{};
        c.ContextFlags = CONTEXT_CONTROL;
        if (!GetThreadContext(h, &c)) continue;
        for (const Slot* s : slots) {
            const auto target = reinterpret_cast<std::uintptr_t>(s->target), copy = reinterpret_cast<std::uintptr_t>(s->orig);
            const std::uintptr_t from = enable ? target : copy, to = enable ? copy : target;
            if (c.Rip >= from && c.Rip < from + s->ownLen) {
                c.Rip = to + (c.Rip - from);
                SetThreadContext(h, &c);
                break;
            }
        }
    }
    for (const Slot* s : slots) {
        DWORD old = 0;
        if (!VirtualProtect(s->target, s->ownLen, PAGE_EXECUTE_READWRITE, &old)) continue;
        std::memcpy(s->target, enable ? s->ownPatch : s->ownSaved, s->ownLen);
        VirtualProtect(s->target, s->ownLen, old, &old);
        FlushInstructionCache(GetCurrentProcess(), s->target, s->ownLen);
    }
    for (HANDLE h : frozen) {
        ResumeThread(h);
        CloseHandle(h);
    }
}

void Reset(Slot* s) {
    s->calls = 0;
    s->logged = 0;
    std::lock_guard<std::mutex> lock(s->seenMu);
    s->seen.clear();
}

std::size_t OnCount() {
    std::size_t n = 0;
    for (auto& [h, s] : g_slots) n += s->on;
    return n;
}

// Hooks every target (resetting its counts); returns how many are on now and how many were skipped.
bool Enable(const std::vector<Target>& targets, std::size_t* added, std::size_t* skipped) {
    *added = *skipped = 0;
    if (!MinHookReady()) return false;
    std::size_t on = OnCount();
    std::vector<Slot*> own;
    for (const auto& t : targets) {
        Slot* s = on + *added < kMaxTraced ? SlotOf(t) : nullptr;
        if (!s) {
            ++*skipped;
            continue;
        }
        if (s->on) continue;
        Reset(s);
        if (s->own) own.push_back(s);
        else MH_QueueEnableHook(s->target);
        s->on = true;
        ++*added;
    }
    // A failed apply may leave some queued hooks off: disabling one that is off later does nothing.
    if (*added && MH_ApplyQueued() != MH_OK) SHVI_LOG("trace: MinHook could not enable every detour");
    ApplyOwn(own, true);
    g_hooked = OnCount();
    return true;
}

std::string SkippedNote(std::size_t skipped) {
    if (!skipped) return {};
    return "; " + std::to_string(skipped) + " skipped (no handler bound, already hooked by the core, or over " +
           std::to_string(kMaxTraced) + ")";
}

std::string CountReport() {
    const double secs = static_cast<double>(std::max<ULONGLONG>(1, GetTickCount64() - g_countStart)) / 1000.0;
    std::vector<Slot*> v;
    std::uint64_t total = 0;
    for (auto& [h, s] : g_slots)
        if (std::uint64_t c = s->calls.load()) v.push_back(s), total += c;
    std::sort(v.begin(), v.end(), [](Slot* a, Slot* b) { return a->calls.load() > b->calls.load(); });
    char b[200];
    std::snprintf(b, sizeof b, "count over %.1f s: %llu calls by game scripts to %zu natives (ours left out)", secs,
                  static_cast<unsigned long long>(total), v.size());
    WriteLine(b);
    for (std::size_t i = 0; i < v.size() && i < static_cast<std::size_t>(kTopCount); ++i) {
        const std::uint64_t c = v[i]->calls.load();
        std::snprintf(b, sizeof b, "%12llu  %10.1f/s  %s", static_cast<unsigned long long>(c),
                      static_cast<double>(c) / secs, NameOf(v[i]).c_str());
        WriteLine(b);
    }
    if (v.size() > static_cast<std::size_t>(kTopCount))
        WriteLine("(" + std::to_string(v.size() - kTopCount) + " more natives were called less often)");
    return "count done: " + std::to_string(total) + " calls to " + std::to_string(v.size()) +
           " natives in " + std::to_string(static_cast<int>(secs + 0.5)) + " s; the top " + std::to_string(kTopCount) +
           " are in trace.log";
}

}  // namespace

std::size_t OwnDetourLength(const std::uint8_t* p, std::size_t avail) {
    std::size_t i = 0;
    while (i < kOwnPatchBytes) {
        const std::uint8_t* c = p + i;
        const std::size_t left = avail - i;
        std::size_t n = 0;
        if (left >= 1 && (c[0] & 0xF8) == 0x50) n = 1;                                            // push r64
        else if (left >= 2 && c[0] == 0x41 && (c[1] & 0xF8) == 0x50) n = 2;                        // push r8..r15
        else if (left >= 4 && c[0] == 0x48 && c[1] == 0x83 && c[2] == 0xEC) n = 4;                 // sub rsp, imm8
        else if (left >= 7 && c[0] == 0x48 && c[1] == 0x81 && c[2] == 0xEC) n = 7;                 // sub rsp, imm32
        else if (left >= 4 && c[0] == 0x83 && c[1] == 0x79 && c[2] == 0x10 && c[3] == 0x00) n = 4;  // cmp [rcx+10h], 0
        else if (left >= 3 && (c[0] & 0xFA) == 0x48 && c[1] == 0x89 && (c[2] & 0xC0) == 0xC0) n = 3;  // mov r64, r64
        else if (left >= 6 && c[0] == 0xC5 && (c[1] & 0x7F) == 0x78 && c[2] == 0x29 && c[4] == 0x24) {
            if ((c[3] & 0xC7) == 0x44) n = 6;                     // vmovaps [rsp+disp8], xmm
            else if ((c[3] & 0xC7) == 0x84 && left >= 9) n = 9;   // vmovaps [rsp+disp32], xmm
        }
        if (!n) return 0;
        i += n;
    }
    return i;
}

OursScope::OursScope() { ++t_ours; }
OursScope::~OursScope() { --t_ours; }
bool Ours() { return t_ours > 0; }

void Configure(Options o) {
    std::lock_guard<std::mutex> lock(g_fileMu);
    if (g_file && o.logPath != g_opts.logPath) {
        std::fclose(g_file);
        g_file = nullptr;
    }
    g_opts = std::move(o);
}

std::string Start(const std::vector<Target>& targets, std::string_view what) {
    const int mode = g_mode.load();
    if (mode == kCount || mode == kFind) return "a trace count or find is running: untrace first";
    if (targets.empty()) return "no native matches " + std::string(what);
    if (mode == kOff) g_calls = 0, g_ours = 0;  // a new trace, not more natives for the running one
    std::size_t added = 0, skipped = 0;
    if (!Enable(targets, &added, &skipped)) return "MinHook is not available: nothing traced";
    if (added) {
        g_mode = kTrace;
        WriteLine("trace on: " + std::string(what) + " (" + std::to_string(added) + " natives)");
    }
    return "tracing " + std::to_string(OnCount()) + " natives (+" + std::to_string(added) + ") into trace.log" +
           SkippedNote(skipped);
}

std::string StartCount(const std::vector<Target>& targets, int seconds) {
    if (g_mode.load() != kOff) Stop();
    seconds = std::clamp(seconds, 1, 300);
    g_calls = 0, g_ours = 0;
    std::size_t added = 0, skipped = 0;
    if (!Enable(targets, &added, &skipped)) return "MinHook is not available: nothing counted";
    g_countStart = GetTickCount64();
    g_countEnd = g_countStart + static_cast<ULONGLONG>(seconds) * 1000;
    g_mode = kCount;
    WriteLine("trace count: " + std::to_string(added) + " natives for " + std::to_string(seconds) + " s");
    return "counting calls to " + std::to_string(added) + " natives for " + std::to_string(seconds) + " s" +
           SkippedNote(skipped);
}

std::string StartFind(const std::vector<Target>& targets, std::vector<std::uint32_t> values) {
    if (values.empty()) return "trace find V1 V2 ...: the values (low 32 bits) to watch for";
    if (g_mode.load() != kOff) Stop();
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    g_find = new std::vector<std::uint32_t>(std::move(values));  // no detour is on: safe to replace
    g_findLines = 0;
    g_calls = 0, g_ours = 0;
    std::size_t added = 0, skipped = 0;
    if (!Enable(targets, &added, &skipped)) return "MinHook is not available: nothing watched";
    g_mode = kFind;
    const std::size_t nv = g_find.load()->size();
    WriteLine("trace find: " + std::to_string(nv) + " values over " + std::to_string(added) + " natives");
    return "watching " + std::to_string(added) + " natives for " + std::to_string(nv) + " values into trace.log (at most " +
           std::to_string(kMaxFindLines) + " lines)" + SkippedNote(skipped);
}

std::string Stop() {
    const int mode = g_mode.exchange(kOff);  // detours still on pass calls straight through from here
    std::vector<Slot*> on, own;
    for (auto& [h, s] : g_slots)
        if (s->on) {
            if (s->own) own.push_back(s);
            else MH_QueueDisableHook(s->target);
            on.push_back(s);
        }
    if (on.empty()) return "nothing is traced";
    if (MH_ApplyQueued() != MH_OK) SHVI_LOG("trace: MinHook could not disable every detour");
    ApplyOwn(own, false);
    for (Slot* s : on) s->on = false;
    g_hooked = 0;
    if (mode == kCount) return CountReport();
    if (mode == kFind) {
        const int lines = std::min(g_findLines.load(), kMaxFindLines);
        WriteLine("find off: " + std::to_string(lines) + " calls logged");
        return "find off: " + std::to_string(lines) + " calls logged in trace.log";
    }
    for (Slot* s : on) {
        char b[200];
        std::snprintf(b, sizeof b, "trace off: %s called %llu times, %d distinct calls logged", NameOf(s).c_str(),
                      static_cast<unsigned long long>(s->calls.load()), std::min(s->logged.load(), kMaxLinesPerNative));
        WriteLine(b);
    }
    return "stopped tracing " + std::to_string(on.size()) + " natives; their totals are in trace.log";
}

std::string Status() {
    const int mode = g_mode.load();
    if (mode == kCount) {
        const ULONGLONG now = GetTickCount64();
        return "counting calls to " + std::to_string(OnCount()) + " natives, " +
               std::to_string(g_countEnd > now ? (g_countEnd - now + 999) / 1000 : 0) + " s left";
    }
    if (mode == kFind) return "watching " + std::to_string(OnCount()) + " natives, " +
                              std::to_string(g_findLines.load()) + " calls logged";
    const std::size_t n = OnCount();
    return n ? "tracing " + std::to_string(n) + " natives into trace.log" : "nothing is traced";
}

std::optional<std::string> Poll() {
    if (g_mode.load() != kCount || GetTickCount64() < g_countEnd) return std::nullopt;
    return Stop();
}

Stats GetStats() {
    Stats s;
    s.hooked = g_hooked.load();
    s.calls = g_calls.load();
    s.oursSkipped = g_ours.load();
    s.lines = g_lines.load();
    return s;
}

}  // namespace shvi::trace
