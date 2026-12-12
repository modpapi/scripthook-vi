// The seam between the generic core and one game build family.
// Everything that knows a byte pattern, a struct offset, a native hash or a
// script name lives behind this interface (src/games/<game>/).
#pragma once
#include "game_ready.h"
#include "invoker.h"
#include "native_context.h"
#include "native_table.h"
#include "online_guard.h"
#include "pattern.h"
#include "pe.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace shvi {

// Set by the core DLL; a profile calls it after the engine's physics fence when the
// opt-in post-physics hook is installed. Stays null in tools that link the profiles
// without the core (shvi_scan, shvi_tests).
extern std::atomic<void (*)()> g_postPhysicsHook;

struct HostInfo {
    HMODULE exe = nullptr;
    std::wstring exePath, exeName, exeDir;
    std::wstring shviDir;  // ScriptHookVI.dll config, plugins and log
    pe::FileVersion version;
};

enum class ResolveResult { Ok, Retry /* code not unpacked yet */, Unsupported };

class GameProfile {
public:
    using TickFn = void (*)();
    virtual ~GameProfile() = default;

    virtual const char* Name() const = 0;
    virtual bool Matches(const HostInfo& host) const = 0;
    virtual std::uint32_t Build() const = 0;

    // Preflight guard inputs.
    virtual std::vector<std::wstring_view> AntiCheatModules() const = 0;
    virtual std::vector<std::wstring_view> OnlineCommandLineFlags() const = 0;

    // Find everything the core needs. Called repeatedly while it returns Retry.
    virtual ResolveResult Resolve(const HostInfo& host, const pe::Module& exe, std::string* log) = 0;

    // What the invoker calls for a hash: an engine thunk or a VI script native
    // (engine_call.h), or nothing.
    virtual NativeTarget FindTarget(std::uint64_t hash) = 0;

    // The signature set, exposed so tools/scan can check it against an exe on
    // disk. Profiles that keep their targets private return {}.
    virtual std::vector<scan::Target> ScanTargets() const { return {}; }
    virtual rage::VectorFixupFn VectorFixup() const { return rage::GenericVectorFixup; }
    // What the invoker must undo after a native faults (Invoker::FaultRecovery). Valid once Resolve() returned Ok.
    virtual Invoker::FaultRecovery NativeFaultRecovery() const { return {}; }

    // Arrange for tick() to be called once per frame on the game's script
    // thread, with a valid script context active.
    virtual bool InstallTick(TickFn tick) = 0;
    virtual void RemoveTick() = 0;

    // Runtime guard probe; uses InvokeUnchecked. Game thread.
    virtual GameMode QueryMode(Invoker& inv) = 0;

    // Is the game in play (GTA V's eGameState::Playing)? Game thread, each tick.
    // Unknown keeps plugins off (ReadyGate).
    virtual Readiness GameReady() { return Readiness::Unknown; }

    virtual std::uint64_t* GlobalPtr(std::int32_t /*index*/) { return nullptr; }

    // Entities (ABI 1.2). A reference is the game's 16-byte script entity
    // reference (two u64). WorldGetAll returns the live count or a negative
    // SHVI_E_* status (-4 = unsupported). Game thread, inside a script callback.
    virtual int WorldGetAll(std::uint32_t /*kind*/, std::uint64_t* /*refs*/, int /*max*/) { return -4; }
    virtual void* EntityPtr(const std::uint64_t* /*ref*/) { return nullptr; }

    // Module statics (ABI 1.3, VI's getGlobalPtr): field `field` of module
    // `module`'s statics as seen by the first live script instance running
    // program `program` (module 0 = that program's own statics). Game thread.
    virtual void* StaticPtr(std::uint32_t /*program*/, std::uint32_t /*module*/, std::uint32_t /*field*/) { return nullptr; }

    // ABI 1.6: run a function of a linked script program on the script thread this tick
    // borrowed. A negative SHVI_E_* status when it cannot (-4 = unsupported).
    virtual int CallScriptFunction(std::uint32_t /*program*/, std::uint32_t /*offset*/, const std::uint64_t* /*args*/,
                                   std::uint32_t /*argc*/, std::uint64_t* /*ret*/, std::uint32_t /*retc*/) {
        return -4;
    }
    // ABI 1.7: a strong, script-owned reference to a script object (see shvi.h script_object_pin).
    virtual int PinScriptObject(std::uint64_t /*object*/, std::uint64_t* /*pin*/) { return -4; }
    virtual int UnpinScriptObject(std::uint64_t /*pin*/) { return -4; }
    // ABI 1.8: the game's own HUD text (see shvi.h hud_subtitle_show / hud_help_show).
    virtual int ShowSubtitle(const char* /*text*/, std::int32_t /*durationMs*/) { return -4; }
    virtual int ClearSubtitle() { return -4; }
    virtual int ShowHelp(const char* /*text*/, std::int32_t /*durationMs*/, std::uint64_t* /*id*/) { return -4; }
    virtual int ClearHelp(std::uint64_t /*id*/) { return -4; }
    // ABI 1.9: run native calls as a running script (see shvi.h script_context_enter).
    virtual int EnterScriptContext(std::uint32_t /*program*/) { return -4; }
    virtual int LeaveScriptContext() { return -4; }
    // Ends every open script context on this thread before a plugin script yields: every plugin fiber
    // runs on the same game thread, so the next one must not inherit them. Returns how many were open.
    virtual std::size_t EndScriptContexts() { return 0; }
    // ABI 1.9: an async native called from a script wrapper with a closed Task type.
    virtual int CallNativeTask(std::uint64_t /*native*/, std::uint64_t /*taskType*/, const std::uint64_t* /*args*/,
                               std::uint32_t /*argc*/, std::uint64_t* /*task*/) { return -4; }
    // ABI 1.9: Task.IsCompleted, as the game's scripts check it.
    virtual int TaskIsCompleted(std::uint64_t /*task*/, std::int32_t* /*done*/) { return -4; }
    // ABI 1.10: 0 when this tick follows a script that may own entities (see shvi.h script_owner_tick); -2 after
    // asking for a tick that does.
    virtual int OwnerTick() { return 0; }
    // ABI 1.14 game_call with SHVI_CALL_SCRIPT_HEAP: runs fn(user) on this thread inside the game's script heap.
    // 0, -4 when the build's heaps are not known, -6 when fn (or entering the heap) faulted.
    virtual int RunInScriptHeap(void (* /*fn*/)(void*), void* /*user*/) { return -4; }
    // ABI 1.12 ped_create: true when this build creates a ped through a script wrapper.
    virtual bool SupportsPedCreate() const { return false; }
    // Starts the creation through the game's own script wrapper and returns its Task (not yet finished).
    // SHVI_E_NOT_READY when this tick's script may not own the ped; SHVI_E_UNSUPPORTED where not supported.
    virtual int PedCreateStart(std::uint64_t /*model*/, float /*x*/, float /*y*/, float /*z*/, float /*heading*/,
                               std::uint64_t* /*task*/) { return -4; }
    // The task's status byte and the 16-byte entity reference it holds (zeros while there is none). Guarded read.
    virtual int ReadCreationTask(std::uint64_t /*task*/, std::int32_t* /*status*/, std::uint64_t* /*ref*/) { return -4; }

    // The game's WAIT function, if one is bound. Plugin calls to it are turned
    // into a fiber yield: calling the real one would put the borrowed game
    // thread to sleep instead of the plugin.
    virtual std::uint64_t WaitNativeHash() const { return 0; }

    // The native table the profile loaded for this build (names, ids, types), for the console and the
    // tracer. Null when none loaded. Valid once Resolve() returned Ok.
    virtual const NativeTable* LoadedNatives() const { return nullptr; }
    // The script VM thread and the name hash of the program it runs, while a game script's own call is
    // on this thread (the tracer's log). Cheap and guarded; false when not known.
    virtual bool CurrentScript(std::uintptr_t* /*thread*/, std::uint32_t* /*program*/) { return false; }
};

std::vector<std::unique_ptr<GameProfile>> CreateGta6Profiles();

}  // namespace shvi
