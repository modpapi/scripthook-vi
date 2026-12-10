// GENERIC (VI native handlers). The native call tracer: logs the game scripts' own calls to chosen
// natives to shvi\trace.log, to find out what an unnamed native does. Driven by the console
// (console.h: trace NAME | PREFIX* | 0xID, trace count SECONDS, trace find V..., untrace).
//
// How a handler is traced: each one gets its own 32-byte stub (mov rdx, slot; mov rax, Entry;
// jmp rax) and a MinHook detour from the handler to that stub. Handlers take one argument (the
// ViNativeContext in rcx), so rdx is free to carry the slot. Entry copies the argument cells,
// calls the original through MinHook's trampoline, then logs the call with the result cells.
// One generic Entry serves every handler. A prologue MinHook can't move takes the fallback detour
// below (122 of the 6,827 handlers of Xbox 1.0.2.1; shvi_scan --hookable checks a build).
//
// Ours: calls made by the hook or by plugins are left out. The invoker and the core's tick hold an
// OursScope (a thread-local count) around everything they run, and Entry passes such calls
// straight to the original.
//
// Safety: logging runs under an SEH guard and never takes a lock around a memory read; distinct
// calls are kept per native (capped), lines are capped, slots and stubs are never freed. untrace
// only disables the detours (a game thread may still be inside a stub or a trampoline), so a later
// trace enables the same detour again.
#pragma once
#include "native_table.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace shvi::trace {

// While one is alive on a thread, native calls on that thread are ours: not traced.
class OursScope {
public:
    OursScope();
    ~OursScope();
    OursScope(const OursScope&) = delete;
    OursScope& operator=(const OursScope&) = delete;
};
bool Ours();

// A native to trace: its handler (void(ViNativeContext*)) and what the table says about it.
struct Target {
    std::uint64_t id = 0;                // the handler's own id
    const NativeEntry* entry = nullptr;  // name and types; may be null
    void* handler = nullptr;
};

struct Options {
    std::wstring logPath;  // shvi\trace.log
    // Who made a logged call ("script 0x1234ABCD thread 0x..."); runs on the calling game thread
    // under the tracer's guard. Empty: not logged.
    std::function<std::string()> caller;
    // Reads a string an `any` cell points to (console_args.h StringProbe); may be empty.
    std::function<bool(std::uint64_t, std::string*)> probe;
};
void Configure(Options o);

inline constexpr int kMaxLinesPerNative = 40;    // distinct calls logged per native per trace
inline constexpr std::size_t kMaxSeen = 4096;    // distinct calls remembered per native
inline constexpr int kMaxFindLines = 6000;       // trace find: lines in all
inline constexpr std::size_t kMaxTraced = 8192;  // natives hooked at once (trace count hooks them all)
inline constexpr int kTopCount = 60;             // trace count: natives listed

// Each returns a line for the console. All of these run on one thread (the game thread, from the tick).
std::string Start(const std::vector<Target>& targets, std::string_view what);     // trace NAME...
std::string StartCount(const std::vector<Target>& targets, int seconds);           // trace count
std::string StartFind(const std::vector<Target>& targets, std::vector<std::uint32_t> values);  // trace find
std::string Stop();                                                                // untrace
std::string Status();
// Once per tick: when a count's time is up, stops it and returns its summary.
std::optional<std::string> Poll();

// For tests: what has been seen since the last Start*.
struct Stats {
    std::size_t hooked = 0;          // detours on
    std::uint64_t calls = 0;         // traced calls that reached a detour and were not ours
    std::uint64_t oursSkipped = 0;   // calls passed through as ours
    std::uint64_t lines = 0;         // lines written to the log
};
Stats GetStats();

// The fallback detour, for handlers MinHook can't take: its decoder (hde64) stops at the VEX vmovaps
// that some handler prologues save xmm registers with, even past the 5 bytes it needs. Those handlers
// start with a few position-independent instructions (pushes, sub rsp, vmovaps [rsp+d], the id guard
// cmp): the fallback copies whole ones, at least kOwnPatchBytes, to its trampoline and writes a
// 14-byte absolute jump over them, with the other threads suspended and moved off the bytes.
inline constexpr std::size_t kOwnPatchBytes = 14;
// How many bytes from `code` the fallback would copy, or 0 when an instruction it does not know comes
// first.
std::size_t OwnDetourLength(const std::uint8_t* code, std::size_t avail);

}  // namespace shvi::trace
