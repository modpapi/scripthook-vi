// GENERIC. The in-game native console: call any native by name, look natives up, peek at memory and
// drive the call tracer (trace.h). Opt-in: on only when shvi\console.on exists, since it lets the
// user call arbitrary natives.
//
//   window thread                          game thread (the core's OnTick, once per frame)
//   HookedWndProc -> KeyMessage ─┐
//     ` toggles; while open keys │ input line, history, queued lines (one lock)
//     edit the line and never    └──────────> Tick: runs queued lines and shvi\console.run,
//     reach the game or plugins                   then appends its draw items (rects + text)
//
// Natives are called only from Tick, through Env::call (the core's gated invoker: nothing runs while
// the online guard is latched). Every command and result also goes to shvi\console.log.
// shvi\console.run: its lines run as commands whenever the file changes, even with the console
// closed; `wait MS` pauses between them.
#pragma once
#include "console_args.h"
#include "trace.h"

#include <windows.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace shvi::console {

// What the console needs from the core.
struct Env {
    std::wstring dir;                  // the shvi folder: console.log, console.run, trace.log
    std::vector<NativeEntry> natives;  // the native table the profile loaded (may be empty)
    // Calls a native by hash on the game thread; ret gets 4 cells. False with *why when it was refused,
    // is not bound in this build, or faulted.
    std::function<bool(std::uint64_t hash, const std::vector<std::uint64_t>& cells, std::uint64_t ret[4],
                       std::string* why)>
        call;
    // A native's VI handler (void(ViNativeContext*)) for the tracer, or null when none is bound.
    std::function<void*(const NativeEntry&)> handler;
    // Who makes the current native call, for trace.log ("script 0x... thread 0x..."); may be empty.
    std::function<std::string()> caller;
};

// Reads a short printable NUL-terminated string at an address: VirtualQuery first, then a guarded copy.
bool ProbeString(std::uint64_t address, std::string* out);
// Copies n bytes from address when every page is committed and readable; false otherwise.
bool ReadMemory(std::uint64_t address, void* out, std::size_t n);

class Console {
public:
    explicit Console(Env env);

    // Window thread: a window message. True when the console took it (do not pass it on).
    bool KeyMessage(UINT msg, WPARAM w, LPARAM l);
    bool Open() const;

    // Game thread, once per tick, never while the online guard is latched. nativesAllowed: the
    // game is in play (the plugin gate is open). Runs queued lines, console.run and the tracer's
    // poll; when open, appends the draw items. True when it appended any.
    bool Tick(bool nativesAllowed);

    // Runs one line now (game thread). For Tick, console.run and the tests.
    void Execute(const std::string& line);
    // Lines shown so far (oldest first), for the tests.
    std::vector<std::string> Lines() const;
    const std::vector<Result>& Results() const { return results_; }
    void SetNativesAllowed(bool on) { nativesAllowed_ = on; }

private:
    struct Line {
        std::string text;
        std::uint32_t rgba;
    };
    void Print(const std::string& s, std::uint32_t rgba);
    void Record(const std::string& s);
    void Edit(UINT vk);  // under mu_
    void SetInput(std::string s);
    void Draw();
    void RunFile();

    void Help();
    void CallNative(const NativeEntry* n, std::uint64_t hash, const std::string& name, const std::vector<std::string>& params,
                    const std::string& ret, const std::vector<std::string>& tokens, std::size_t first);
    void Info(const std::vector<std::string>& t);
    void Find(const std::vector<std::string>& t);
    void Peek(const std::vector<std::string>& t);
    void Trace(const std::vector<std::string>& t);
    bool Word(const std::string& upper, std::string_view type, std::uint64_t out[2]);
    bool CallCells(std::uint64_t hash, const std::vector<std::uint64_t>& cells, std::uint64_t ret[4], std::string* why);
    std::vector<trace::Target> Targets(const std::vector<const NativeEntry*>& natives) const;

    Env env_;
    NativeCatalog catalog_;
    bool nativesAllowed_ = false;

    // Shared with the window thread.
    mutable std::mutex mu_;
    bool open_ = false;
    std::string input_;
    std::size_t cursor_ = 0;
    std::vector<Line> lines_;
    int scroll_ = 0;  // lines scrolled up from the bottom
    std::vector<std::string> history_;
    int histPos_ = -1;
    std::deque<std::string> queue_;  // entered lines, run by Tick
    bool swallowChar_ = false;       // the character message of the toggle key

    // Game thread only.
    std::string suggestFor_;                     // the input the suggestions below were made for
    std::vector<const NativeEntry*> suggest_;
    std::vector<Result> results_;  // $1, $2, ...
    alignas(16) std::uint64_t scratch_[kScratchBuffers][kScratchCells] = {};
    std::FILE* log_ = nullptr;
    std::mutex logMu_;
    FILETIME runStamp_{};
    bool runSeen_ = false;
    ULONGLONG runCheck_ = 0, runResume_ = 0;
    std::deque<std::string> runLines_;
};

// The core's one console. Start creates it when shvi\console.on exists (false: off).
bool Start(Env env);
bool Enabled();
bool KeyMessage(UINT msg, WPARAM w, LPARAM l);  // false when off
bool Tick(bool nativesAllowed);                 // false when off
// The online guard latched (game thread): tracing stops and the console closes for good.
void Latched();

// Hook point for keyboard input blocking: true while the console is open, so the game should not
// see the keyboard (the core passes this to its input block; see core_main.cpp OnTick).
bool WantsInputBlock();

}  // namespace shvi::console
