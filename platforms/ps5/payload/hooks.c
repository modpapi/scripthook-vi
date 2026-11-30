/* Installing the in-game hooks — see hooks.h. Console glue over the host-tested byte builders. */
#include "hooks.h"

#include <string.h>

#include <sys/mman.h>

#include <ps5/kernel.h>
#include <ps5/klog.h>

#include "detour.h"
#include "inject.h"
#include "profile.h"

#define SHVI_HOOK_PAGE 0x4000ull /* one 16 KiB PS5 page holds the control page comfortably */

/* Write `len` bytes into the target at `addr`, adding PROT_WRITE for the poke if the page is read-only
 * (the GOT lives in RELRO data; the call-site lives in R-X text). Restores the original protection.
 * Returns 0, or -1. */
static int
poke(pid_t pid, uint64_t addr, const void *buf, size_t len) {
    int prot = kernel_get_vmem_protection(pid, (intptr_t)addr, len);
    int added = 0;
    if (prot >= 0 && !(prot & PROT_WRITE)) {
        if (kernel_set_vmem_protection(pid, (intptr_t)addr, len, prot | PROT_WRITE)) {
            return -1;
        }
        added = 1;
    }
    int rc = kernel_proc_copyin(pid, buf, (intptr_t)addr, len);
    if (added) {
        kernel_set_vmem_protection(pid, (intptr_t)addr, len, prot);
    }
    return rc ? -1 : 0;
}

/* shvi_reader over the game process: copy `n` bytes at absolute `addr` out of `pid`. ctx is &pid. */
static int
game_reader(void *ctx, uint64_t addr, void *buf, size_t n) {
    pid_t pid = *(pid_t *)ctx;
    return kernel_proc_copyout(pid, (intptr_t)addr, buf, n) ? -1 : 0;
}

/* Give a failed allocation back (its own begin/end, used on an error path during tramp setup). */
static void
drop_page(pid_t pid, uint64_t addr, size_t len) {
    remote_ctx c;
    if (remote_begin(&c, pid) == 0) {
        remote_munmap(&c, (int64_t)addr, len);
    }
    remote_end(&c);
}

/* abs distance between two addresses. */
static uint64_t
udist(uint64_t a, uint64_t b) {
    return a > b ? a - b : b - a;
}

/* Place a 14-byte absolute-jump stub to `dst` on an R-X page within +/-2 GiB of `near`, so a 5-byte
 * `call rel32` at `near` can reach the far-mapped thunk `dst` (the stub jumps the rest absolutely). The
 * mod image maps high (kernel-chosen, >2 GiB from the game's text), so the tick call-site -- an E8 in the
 * game -- cannot reach the thunk directly; this bridges the gap.
 *
 * Finding a free page NEAR the low game text is the hard part: kernel_get_vmem_protection and a 1-byte
 * kernel read both report unmapped memory as present (proven on hardware), so they cannot locate a gap.
 * Instead we ASK the kernel: mmap with an address hint and no MAP_FIXED places the page at that exact
 * address when it is free (and never clobbers -- it returns the next free spot otherwise). The game's low
 * region (eboot + libraries) ends a few hundred MiB up, so a mid-range hint like 256 MiB lands just above
 * it, free and well inside a rel32's +/-2 GiB of the call-site (all confirmed on hardware). We try a few
 * ascending hints and take the first that lands in range; each outcome is logged so a miss is diagnosable.
 * Returns the stub's address (R-X), or 0 if the kernel never placed a page within reach. */
static uint64_t
alloc_tick_tramp(pid_t pid, uint64_t near, uint64_t dst) {
    const uint64_t PAGE = SHVI_HOOK_PAGE;    /* 0x4000 */
    const uint64_t REACH = 0x78000000ull;    /* just under rel32's +/-2 GiB */
    /* Clean mid-range hints, all within rel32 range of the low call-site, ascending so the first free one
     * sits just above the game's own mappings. A call-site-relative hint is included for generality. */
    uint64_t hints[] = {
        0x10000000ull, 0x20000000ull, 0x08000000ull,
        (near + 0x01000000ull) & ~(PAGE - 1),
        0x30000000ull, 0x48000000ull, 0x60000000ull,
    };
    for (size_t i = 0; i < sizeof(hints) / sizeof(hints[0]); ++i) {
        remote_ctx c;
        if (remote_begin(&c, pid)) {
            remote_end(&c);
            return 0;
        }
        int ok = 0;
        int64_t got = remote_mmap_hint(&c, (int64_t)hints[i], PAGE, PROT_READ | PROT_WRITE, &ok);
        remote_end(&c);
        if (!ok) {
            klog_printf("shvi: hooks: tick tramp hint %#llx -> mmap failed\n",
                        (unsigned long long)hints[i]);
            continue;
        }
        uint64_t d = udist((uint64_t)got, near);
        klog_printf("shvi: hooks: tick tramp hint %#llx -> %#llx (dist %#llx, %s)\n",
                    (unsigned long long)hints[i], (unsigned long long)got, (unsigned long long)d,
                    d < REACH ? "IN RANGE" : "too far");
        if (d >= REACH) {
            drop_page(pid, (uint64_t)got, PAGE);
            continue;
        }
        uint8_t stub[14];
        shvi_emit_abs_jmp(stub, dst);
        if (kernel_proc_copyin(pid, stub, (intptr_t)got, sizeof(stub)) ||
            kernel_set_vmem_protection(pid, (intptr_t)got, PAGE, PROT_READ | PROT_EXEC)) {
            klog_printf("shvi: hooks: tick tramp write/protect @%#llx failed\n", (unsigned long long)got);
            drop_page(pid, (uint64_t)got, PAGE);
            return 0;
        }
        klog_printf("shvi: hooks: tick tramp @%#llx reaches thunk %#llx (callsite %#llx)\n",
                    (unsigned long long)got, (unsigned long long)dst, (unsigned long long)near);
        return (uint64_t)got;
    }
    klog_printf("shvi: hooks: tick tramp: kernel placed no page within +/-2GiB of %#llx\n",
                (unsigned long long)near);
    return 0;
}

uint64_t
shvi_game_base(pid_t pid) {
    intptr_t b = kernel_dynlib_mapbase_addr(pid, 0); /* handle 0 = the main executable */
    return b > 0 ? (uint64_t)b : 0;
}

/* Resolve a runtime export or log and fail. */
static uint64_t
need_export(const shvi_mapped_image *m, const shvi_elf_image *img, const uint8_t *elf, const char *name) {
    uint64_t a = shvi_image_export(m, img, elf, name);
    if (!a) {
        klog_printf("shvi: hooks: missing export %s\n", name);
    }
    return a;
}

/* Start the decoupled runtime thread: a real game thread (the game's own scePthreadCreate -- its libc is
 * fully initialized, unlike our injected image's partial CRT) running the image's `entry`
 * (shvi_ps5_runtime_thread). It runs the engine frame on a clean stack we own, so that work leaves the
 * game's hot PLAYER_PED_ID tick thread (where it crashes the game). The ScePthread handle out-slot and the
 * thread name are staged in the spare tail of the 16 KiB control page (well past the struct). Returns 0, or
 * -1 (the runtime is then resident but never ticked -- non-fatal to the install). */
static int
spawn_runtime_thread(pid_t pid, uint64_t ctrl_addr, uint64_t entry) {
    intptr_t create = remote_resolve(pid, "scePthreadCreate");
    if (!create) {
        klog_printf("shvi: hooks: scePthreadCreate unresolved; runtime thread not started\n");
        return -1;
    }
    uint64_t handle_addr = ctrl_addr + 0x800;  /* ScePthread* out (8 bytes) */
    uint64_t name_addr = ctrl_addr + 0x810;    /* the thread name string */
    uint64_t zero = 0;
    static const char name[] = "shvi_rt";
    if (kernel_proc_copyin(pid, &zero, (intptr_t)handle_addr, sizeof(zero)) ||
        kernel_proc_copyin(pid, name, (intptr_t)name_addr, sizeof(name))) {
        klog_printf("shvi: hooks: stage runtime-thread args failed\n");
        return -1;
    }
    remote_ctx c;
    if (remote_begin(&c, pid)) {
        remote_end(&c);
        klog_printf("shvi: hooks: attach for runtime-thread spawn failed\n");
        return -1;
    }
    /* int scePthreadCreate(ScePthread *thr, const ScePthreadAttr *attr, void *(*entry)(void *), void *arg,
     *                      const char *name); arg = the control page, so the thread can read usleep_fn. */
    int ok = 0;
    int64_t rc = remote_call(&c, create, handle_addr, 0, entry, ctrl_addr, name_addr, 0, &ok);
    remote_end(&c);
    if (!ok || rc != 0) {
        klog_printf("shvi: hooks: scePthreadCreate -> ok %d, rc %lld\n", ok, (long long)rc);
        return -1;
    }
    uint64_t handle = 0;
    kernel_proc_copyout(pid, (intptr_t)handle_addr, &handle, sizeof(handle));
    klog_printf("shvi: hooks: runtime thread started (entry %#llx, handle %#llx)\n",
                (unsigned long long)entry, (unsigned long long)handle);
    return 0;
}

int
shvi_hooks_install(pid_t pid, const shvi_mapped_image *m, const shvi_elf_image *img, const uint8_t *elf,
                   size_t len, shvi_hooks_state *st) {
    (void)len; /* the export lookups use img+elf; len is kept for signature symmetry with imgmap */
    if (!m || !img || !elf || !st) {
        return -1;
    }
    memset(st, 0, sizeof(*st));

    uint64_t game_base = shvi_game_base(pid);
    if (!game_base) {
        klog_printf("shvi: hooks: no game base\n");
        return -2;
    }
    st->game_base = game_base;

    /* Runtime entry points + thunks (all in the image's .dynsym, exported by exports.list). */
    uint64_t rt_start = need_export(m, img, elf, "shvi_ps5_runtime_start");
    uint64_t rt_frame = need_export(m, img, elf, "shvi_ps5_runtime_frame");
    uint64_t rt_pad = need_export(m, img, elf, "shvi_ps5_runtime_pad");
    uint64_t rt_draw = need_export(m, img, elf, "shvi_ps5_runtime_draw_scaleform");
    uint64_t pad_thunk = need_export(m, img, elf, "shvi_ps5_pad_thunk");
    uint64_t tick_thunk = need_export(m, img, elf, "shvi_ps5_tick_thunk");
    uint64_t tick_callee_g = need_export(m, img, elf, "shvi_ps5_tick_callee");
    uint64_t ctrl_global = need_export(m, img, elf, "shvi_ps5_runtime_ctrl");
    uint64_t rt_thread = need_export(m, img, elf, "shvi_ps5_runtime_thread");
    if (!rt_start || !rt_frame || !rt_pad || !rt_draw || !pad_thunk || !tick_thunk || !tick_callee_g ||
        !ctrl_global || !rt_thread) {
        return -1;
    }

    /* Build the control page locally. The hooks are ACTIVATED last (the GOT swap and the call-site
     * patch), only after the control page and the runtime's ctrl global are in place — otherwise a pad
     * read or tick that fires mid-install would dereference a null control page. Everything before the
     * activation block only gathers state (reads, the mmap, copyin) and is harmless if a thunk is not
     * yet reachable. */
    shvi_ps5_control_page cp;
    shvi_control_page_init(&cp, m->base, rt_start, rt_frame, rt_pad, rt_draw, game_base);

    /* The decoupled runtime thread sleeps through the game's sceKernelUsleep between frame-signal polls. */
    cp.usleep_fn = (uint64_t)remote_resolve(pid, "sceKernelUsleep");
    if (!cp.usleep_fn) {
        klog_printf("shvi: hooks: sceKernelUsleep unresolved; runtime thread will spin\n");
    }

    /* ---- verify the build: confirm the expected bytes still sit at every hardcoded RVA. A mismatch
     * means the game updated under us; log it but continue (each path null-checks its own address, and a
     * stale tick/pad address is caught again below), so a partial match still installs what is valid. ---- */
    {
        int nchk = 0;
        const shvi_sig_check *chk = shvi_profile_default_checks(&nchk);
        int res[8];
        if (nchk > (int)(sizeof(res) / sizeof(res[0]))) nchk = (int)(sizeof(res) / sizeof(res[0]));
        int matched = shvi_profile_verify(chk, nchk, game_base, game_reader, &pid, res);
        if (matched != nchk) {
            klog_printf("shvi: hooks: build check %d/%d matched -- game may have updated:\n", matched, nchk);
            for (int i = 0; i < nchk; ++i) {
                if (!res[i]) klog_printf("shvi: hooks:   MISS %s\n", chk[i].name ? chk[i].name : "?");
            }
        }
    }

    /* ---- resolve the tick call-site from the anchor's bytes (fills cp.profile.tick_callsite/return) ---- */
    if (shvi_profile_resolve_tick(&cp.profile, game_base, game_reader, &pid) != 0) {
        klog_printf("shvi: hooks: tick call-site not found in anchor; tick hook skipped\n");
    }

    /* ---- PAD: gather the saved original; the GOT swap comes later ---- */
    int do_pad = 0;
    uint8_t tick_patch[5];
    st->pad_slot = cp.profile.pad_got_slot;
    if (!st->pad_slot) {
        klog_printf("shvi: hooks: pad GOT slot unresolved; PAD hook skipped\n");
    } else {
        if (kernel_proc_copyout(pid, (intptr_t)st->pad_slot, &st->pad_original, 8)) {
            klog_printf("shvi: hooks: read pad GOT slot failed\n");
            return -4;
        }
        cp.pad_original = st->pad_original;
        cp.installed |= SHVI_PROF_PAD;
        do_pad = 1;
    }

    /* ---- TICK: gather the original callee + build the patch; the call-site write comes later ----
     * The tick hook is OPTIONAL (hooks.h): every failure below only skips the tick (the runtime stays
     * resident, driven by the pad hook) instead of failing the whole install -- a tick failure must not
     * take the pad hook down with it. */
    int do_tick = 0;
    st->tick_callsite = cp.profile.tick_callsite;
    if (!st->tick_callsite) {
        klog_printf("shvi: hooks: tick call-site unresolved (game_profile.h TODO); runtime resident but "
                    "un-ticked\n");
    } else if (kernel_proc_copyout(pid, (intptr_t)st->tick_callsite, st->tick_orig, 5)) {
        klog_printf("shvi: hooks: read tick call-site failed; tick skipped\n");
    } else {
        uint64_t callee = 0;
        if (shvi_callsite_target(st->tick_orig, st->tick_callsite, &callee) != 0) {
            klog_printf("shvi: hooks: tick call-site is not a `call rel32` (%02x); tick skipped\n",
                        st->tick_orig[0]);
        } else {
            /* Aim the call-site at the thunk. The image maps >2 GiB away, so a direct rel32 almost never
             * reaches; fall back to a reach-extending stub placed within rel32 range of the call-site. */
            uint64_t reach = tick_thunk;
            if (shvi_callsite_call(tick_patch, st->tick_callsite, tick_thunk) != 0) {
                st->tick_tramp = alloc_tick_tramp(pid, st->tick_callsite, tick_thunk);
                if (st->tick_tramp && shvi_callsite_call(tick_patch, st->tick_callsite, st->tick_tramp) == 0) {
                    reach = st->tick_tramp;
                    klog_printf("shvi: hooks: tick thunk out of rel32 range; bridged via stub @%#llx\n",
                                (unsigned long long)st->tick_tramp);
                } else {
                    reach = 0;
                    klog_printf("shvi: hooks: tick thunk out of rel32 range and no near page; tick "
                                "skipped\n");
                }
            }
            if (reach) {
                cp.tick_callee = callee;
                cp.installed |= SHVI_PROF_TICK;
                do_tick = 1;
            }
        }
    }

    /* ---- allocate the control page in the game and copy it in (with pad_original / tick_callee) ---- */
    remote_ctx c;
    if (remote_begin(&c, pid)) {
        remote_end(&c);
        klog_printf("shvi: hooks: attach for ctrl mmap failed\n");
        return -3;
    }
    int ok = 0;
    int64_t ctrl = remote_mmap(&c, SHVI_HOOK_PAGE, PROT_READ | PROT_WRITE, &ok);
    remote_end(&c);
    if (!ok) {
        klog_printf("shvi: hooks: ctrl page mmap failed\n");
        return -3;
    }
    st->ctrl_addr = (uint64_t)ctrl;
    if (kernel_proc_copyin(pid, &cp, (intptr_t)ctrl, sizeof(cp))) {
        klog_printf("shvi: hooks: copy ctrl page failed\n");
        return -4;
    }

    /* ---- publish state the thunks read, BEFORE activating them ---- */
    if (poke(pid, ctrl_global, &st->ctrl_addr, 8)) {
        klog_printf("shvi: hooks: set runtime ctrl global failed\n");
        return -4;
    }
    if (do_tick && poke(pid, tick_callee_g, &cp.tick_callee, 8)) { /* the thunk's tail-call target */
        klog_printf("shvi: hooks: seed tick_callee failed\n");
        return -4;
    }

    /* ---- activate: swap the GOT slot and patch the call-site, now that reads are safe ---- */
    if (do_pad) {
        if (poke(pid, st->pad_slot, &pad_thunk, 8)) {
            /* Non-fatal, mirroring TICK: a failed pad GOT swap (e.g. a read-only RELRO page or a
             * transient at an early game stage) must not take the tick + runtime thread down with it. */
            klog_printf("shvi: hooks: write pad GOT slot failed; PAD skipped (non-fatal)\n");
            do_pad = 0;
        } else {
            st->installed |= SHVI_PROF_PAD;
        }
    }
    if (do_tick) {
        if (poke(pid, st->tick_callsite, tick_patch, 5)) {
            klog_printf("shvi: hooks: write tick call-site failed; TICK skipped (non-fatal)\n");
            do_tick = 0;
        } else {
            st->installed |= SHVI_PROF_TICK;
            st->tick_hooked = 1;
        }
    }

    /* ---- start the decoupled runtime thread (runs runtime_frame off the hot tick thread). Non-fatal: a
     * failure leaves the runtime resident but un-ticked, same as an unresolved tick. ---- */
    int thread_ok = spawn_runtime_thread(pid, st->ctrl_addr, rt_thread) == 0;

    klog_printf("shvi: hooks installed: ctrl@%#llx base %#llx, PAD %s, TICK %s, RT-THREAD %s\n",
                (unsigned long long)st->ctrl_addr, (unsigned long long)game_base,
                (st->installed & SHVI_PROF_PAD) ? "on" : "off",
                st->tick_hooked ? "on" : "off(unresolved)", thread_ok ? "on" : "off");
    return 0;
}

void
shvi_hooks_uninstall(pid_t pid, const shvi_hooks_state *st) {
    if (!st) {
        return;
    }
    if ((st->installed & SHVI_PROF_PAD) && st->pad_slot && st->pad_original) {
        poke(pid, st->pad_slot, &st->pad_original, 8);
    }
    if (st->tick_hooked && st->tick_callsite) {
        poke(pid, st->tick_callsite, st->tick_orig, 5);
    }
    /* The control page -- and the tick trampoline page, if one was allocated -- stay mapped on purpose: a
     * thunk mid-flight may still be executing in the trampoline or dereferencing the control page just as
     * the call-site is restored. One 16 KiB page per injection is negligible against the game's budget. */
}
