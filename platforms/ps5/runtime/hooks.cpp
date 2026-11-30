// ScriptHook VI PS5 — the in-game hook entry thunks.
//
// The loader installs two hooks that enter the runtime (platforms/ps5/payload/hooks.c):
//
//   PAD  : the scePadReadState import GOT slot is swapped to shvi_ps5_pad_thunk. The thunk calls the
//          original scePadReadState (saved in the control page), then hands the button mask to
//          shvi_ps5_runtime_pad and writes back what the game should still see, so the menu claims its
//          own buttons without the game feeling them.
//   TICK : a `call rel32` inside a once-per-frame native is redirected to shvi_ps5_tick_thunk. The thunk
//          ticks the runtime once, then tail-calls the original callee (saved by the loader in
//          shvi_ps5_tick_callee) so the game's control flow is unchanged.
//
// The thunks live in the mapped runtime image and are exported (shvi_ps5_*) so the loader can resolve
// their addresses. They read the control page through shvi_ps5_runtime_ctrl (runtime.cpp). The tick
// thunk is naked x86-64 asm — it must leave the callee's arguments and stack exactly as the game set
// them — so it is built only for the console; the host dry run never installs hooks.
#include "game_profile.h"
#include "runtime.h"

#include <atomic>
#include <cstdint>

// Defined in runtime.cpp; the loader writes the control-page game address here before runtime_start.
extern "C" shvi_ps5_control_page* shvi_ps5_runtime_ctrl;

// Called by the tick thunk on every anchor hit, on the game's hot PLAYER_PED_ID thread. This MUST stay
// trivial: running the engine frame here (on that thread, mid-native-dispatch) crashes the game (proven on
// hardware). So it only reads the game's frame counter (profile.frame_count) and PUBLISHES it via
// shvi_ps5_runtime_signal; a dedicated runtime thread (shvi_ps5_runtime_thread) picks up each new id and
// runs the frame off this hot path. If the frame counter is unresolved (0), it publishes a monotonically
// increasing id so the pump still advances (the thread's poll interval then rate-limits it). Exported so
// the naked-asm thunk can reach it with a direct call.
extern "C" void shvi_ps5_tick_enter(void) {
#if defined(SHVI_TICK_DIAG_NOOP)
    // Diagnostic build (-DSHVI_TICK_DIAG_NOOP): the tick thunk still fires and tail-calls the original
    // callee, but publishes nothing. Isolates the hook mechanism (stub -> thunk -> tail-call) from the
    // per-frame runtime work, to tell which one destabilizes the game on hardware.
    return;
#endif
    shvi_ps5_control_page* ctrl = shvi_ps5_runtime_ctrl;
    std::uint64_t id;
    if (ctrl && ctrl->profile.frame_count) {
        id = *reinterpret_cast<const volatile std::uint32_t*>(
            static_cast<std::uintptr_t>(ctrl->profile.frame_count));
    } else {
        static std::atomic<std::uint64_t> fallback{0};
        id = fallback.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    shvi_ps5_runtime_signal(id);
}

// The original callee the tick thunk tail-calls, filled by the loader at install time. Kept as a
// dedicated symbol (not only the control-page field) so the asm thunk can reach it with one
// rip-relative load. Exported (shvi_ps5_*).
extern "C" std::uint64_t shvi_ps5_tick_callee = 0;

// scePadReadState(int handle, ScePadData* data): ScePadData's first field is `uint32_t buttons`, so the
// button mask is *(uint32_t*)data. Returns the original call's result (>=0 is the number of states
// read); on failure or a null control page it leaves the buttons untouched.
extern "C" int shvi_ps5_pad_thunk(int handle, void* data) {
    shvi_ps5_control_page* ctrl = shvi_ps5_runtime_ctrl;
    using PadReadFn = int (*)(int, void*);
    int rc = -1;
    if (ctrl && ctrl->pad_original) {
        rc = reinterpret_cast<PadReadFn>(static_cast<std::uintptr_t>(ctrl->pad_original))(handle, data);
    }
    if (rc >= 0 && data) {
        std::uint32_t* buttons = static_cast<std::uint32_t*>(data);
        *buttons = shvi_ps5_runtime_pad(*buttons);
    }
    return rc;
}

#if defined(SHVI_PLATFORM_PS5)
// The tick entry thunk. Reached by the game's rewritten `call shvi_ps5_tick_thunk`:
//   - save the caller-clobbered registers (the callee's integer arguments live here),
//   - keep the stack 16-aligned across `call shvi_ps5_tick_enter` (ticks the menu once this frame),
//   - restore the registers and stack exactly as the game left them,
//   - tail-jump to the saved original callee, which then returns straight to the game.
// Once-per-frame, so a plain runtime_frame (no frame-id de-duplication) is correct.
extern "C" void shvi_ps5_tick_thunk(void);
__asm__(
    ".text\n"
    ".p2align 4\n"
    ".globl shvi_ps5_tick_thunk\n"
    ".type shvi_ps5_tick_thunk,@function\n"
    "shvi_ps5_tick_thunk:\n"
    "    push %rdi\n"
    "    push %rsi\n"
    "    push %rdx\n"
    "    push %rcx\n"
    "    push %r8\n"
    "    push %r9\n"
    "    push %r10\n"
    "    push %r11\n"
    "    sub  $8, %rsp\n"          // 8 pushes keep rsp%16==8; this makes it 16-aligned for the call
    "    call shvi_ps5_tick_enter\n"
    "    add  $8, %rsp\n"
    "    pop  %r11\n"
    "    pop  %r10\n"
    "    pop  %r9\n"
    "    pop  %r8\n"
    "    pop  %rcx\n"
    "    pop  %rdx\n"
    "    pop  %rsi\n"
    "    pop  %rdi\n"
    "    jmp  *shvi_ps5_tick_callee(%rip)\n"
    ".size shvi_ps5_tick_thunk, .-shvi_ps5_tick_thunk\n");
#endif  // SHVI_PLATFORM_PS5
