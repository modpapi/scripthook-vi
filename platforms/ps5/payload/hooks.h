/* ScriptHook VI PS5 loader — installing the in-game hooks.
 *
 * After the mod image is mapped and its CRT bootstrapped (imgmap), this allocates the shared control
 * page in the game, resolves the runtime entry points and the game profile into it, and installs the
 * two hooks that drive the runtime from inside GTA VI:
 *
 *   PAD  : swap the scePadReadState import GOT slot to the image's shvi_ps5_pad_thunk, saving the
 *          original in the control page so the thunk can call through it.
 *   TICK : redirect the `call rel32` at profile.tick_callsite to the image's shvi_ps5_tick_thunk,
 *          saving the original callee so the thunk can tail-call it. The image maps >2 GiB from the game,
 *          out of a rel32's reach, so the call is pointed at a 14-byte absolute-jump stub placed on a
 *          fresh R-X page near the call-site, which jumps the rest of the way. Optional: skipped (runtime
 *          resident but un-ticked, reported) when the call-site is unresolved or no near page is free,
 *          and a tick failure never fails the install -- the pad hook still goes in.
 *
 * It writes the control-page address into the image's shvi_ps5_runtime_ctrl global so the thunks, the
 * per-frame control block and the Scaleform backend can read the profile. The byte builders it uses
 * (shvi_callsite_call / _target, the profile resolver) are pure and host-tested; this file is the
 * console glue (kernel copyin/out + protect), built against the ps5-payload-sdk.
 */
#ifndef SHVI_PS5_HOOKS_H
#define SHVI_PS5_HOOKS_H

#include <sys/types.h>
#include <stdint.h>
#include <stddef.h>

#include "elfmap.h"
#include "imgmap.h"
#include "../runtime/game_profile.h"

/* What an install did, for logging and uninstall. */
typedef struct {
    uint64_t ctrl_addr;    /* the control page allocated in the game (0 if none) */
    uint32_t installed;    /* OR of SHVI_PROF_PAD / SHVI_PROF_TICK that went in */
    uint64_t game_base;    /* the game's main-module base used for profile_fill */

    uint64_t pad_slot;     /* the GOT slot, for uninstall */
    uint64_t pad_original; /* the scePadReadState it held */

    uint64_t tick_callsite;
    uint8_t  tick_orig[5]; /* the original call bytes at the call-site, for uninstall */
    uint64_t tick_tramp;   /* reach-extending trampoline page (0 if the thunk was reached directly) */
    int      tick_hooked;
} shvi_hooks_state;

/* Resolve the game's main-module base (kernel_dynlib_mapbase_addr(pid, 0)); 0 on failure. */
uint64_t shvi_game_base(pid_t pid);

/* Allocate + fill the control page, install the resolvable hooks, and wire the runtime's ctrl global.
 * `m`/`img`/`elf`/`len` are the mapped image and its parsed form (for the runtime-entry and thunk export
 * lookups). Returns 0 on success (PAD at least installed), or negative:
 *   -1 bad args / a required runtime export missing
 *   -2 could not read the game base
 *   -3 control-page allocation failed
 *   -4 a kernel copyin/out / protect failed
 * On any failure nothing is left half-installed: an already-swapped GOT slot is restored. The TICK hook
 * is optional: a 0 tick_callsite is not a failure (st->tick_hooked stays 0). */
int shvi_hooks_install(pid_t pid, const shvi_mapped_image *m, const shvi_elf_image *img,
                       const uint8_t *elf, size_t len, shvi_hooks_state *st);

/* Undo what shvi_hooks_install did: restore the GOT slot and the call-site bytes. Leaves the control
 * page mapped (freeing it would race the thunks). Safe on a zeroed/partial state. */
void shvi_hooks_uninstall(pid_t pid, const shvi_hooks_state *st);

#endif /* SHVI_PS5_HOOKS_H */
