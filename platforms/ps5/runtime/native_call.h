/* ScriptHook VI PS5 — calling a GTA VI native HANDLER by address.
 *
 * GTA VI natives have no script-draw entry points, but their C++ handlers are ordinary functions the
 * engine invokes with a rage::ViNativeContext — a small header of {args*, ret*, argc} pointing at an
 * argument array and a return slot. The PAD path's per-frame control-blocking calls the
 * DISABLE_CONTROL_ACTION handler this way, and the Scaleform/sound paths reuse it for PLAY_SOUND etc.
 *
 * This is the portable half: it lays out the context exactly as a handler reads it, packs the argument
 * array, and invokes a handler given as a plain function pointer — so a host test drives it with a fake
 * handler and checks the args arrive and the return slot is read back. Only the handler ADDRESS is a
 * game pointer; nothing here is PS5-specific, so it builds and is tested on the desktop
 * (tests/ps5/native_call_tests.c). The handler must run on a thread that carries the game's GtaThread in
 * TLS (the tick thread does) — that is the caller's responsibility, not this layout's.
 */
#ifndef SHVI_PS5_NATIVE_CALL_H
#define SHVI_PS5_NATIVE_CALL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHVI_VI_MAX_ARGS 8
#define SHVI_VI_MAX_RET  4

/* The header a native handler is handed (by pointer, in rdi). The first three members match the game's
 * rage::ViNativeContext {args*, ret*, argc}; the backing arrays follow so one stack value holds
 * everything. Build it with shvi_vi_call_init, never by hand, so args/ret point at a[]/r[]. */
typedef struct shvi_vi_call {
    uint64_t* args;             /* -> a[]  (handler reads argument i from args[i]) */
    uint64_t* ret;             /* -> r[]  (handler writes its result to ret[0]) */
    uint32_t argc;
    uint32_t _pad;
    uint64_t a[SHVI_VI_MAX_ARGS];
    uint64_t r[SHVI_VI_MAX_RET];
} shvi_vi_call;

/* Wire args/ret to the inline arrays and zero them. Clamps argc to SHVI_VI_MAX_ARGS. */
void shvi_vi_call_init(shvi_vi_call* c, uint32_t argc);

/* A native handler: invoked with the context pointer. */
typedef void (*shvi_vi_handler)(void* ctx);

/* Pack argv[0..argc) into a fresh context, call `fn(&ctx)`, and return ret[0]. `fn` and `argv` may be
 * NULL/zero-argc; a NULL `fn` is a no-op returning 0 (so an unresolved handler is inert). */
uint64_t shvi_vi_invoke(shvi_vi_handler fn, const uint64_t* argv, uint32_t argc);

/* Call DISABLE_CONTROL_ACTION(group=0, control=ids[i], disableRelated=1) for each of the `n` control
 * ids, through handler `fn`. A NULL `fn` or NULL/empty `ids` disables nothing. Returns the count
 * actually dispatched. This is the per-frame control block the menu issues while it owns input. */
int shvi_vi_disable_controls(shvi_vi_handler fn, const int32_t* ids, int n);

#ifdef __cplusplus
}
#endif
#endif /* SHVI_PS5_NATIVE_CALL_H */
