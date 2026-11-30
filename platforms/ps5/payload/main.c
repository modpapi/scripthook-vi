/* ScriptHook VI PS5 loader (shvi_loader.elf): the payload sent to the console's ELF loader.
 *
 * Today (milestone 1): find the running GTA VI process, make it write a line to
 * /data/shvi/hello.log from inside its own address space, and report the pid
 * and fd by on-screen notification + kernel log. It also lists the mod images
 * installed in /data/shvi/mods/ (<mod>.elf, built by shvi_add_mod for ps5):
 * mapping them into the game is the next milestone (W^X code mapping), so they
 * are reported, not started. Send a mod image to the ELF loader on its own for a
 * dry run outside the game. Story mode / offline only.
 *
 * Usage (argv from the ELF loader): optional argv[1] overrides the process
 * name to match (default "eboot.bin").
 */
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <ps5/klog.h>
#include <ps5/kernel.h>

#include "proc.h"
#include "inject.h"
#include "elfmap.h"
#include "dynsym.h"
#include "imgmap.h"
#include "hooks.h"
#include "profile.h"

#define LOG_DIR  "/data/shvi"
#define LOG_PATH LOG_DIR "/hello.log"
#define MODS_DIR LOG_DIR "/mods"
#define PREFLIGHT_PATH LOG_DIR "/preflight.txt"

/* Declared by the SDK samples (notify_debug/main.c), not in a public header. */
typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

static void
notify(const char *fmt, ...) {
    notify_request_t req;
    memset(&req, 0, sizeof(req));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(req.message, sizeof(req.message), fmt, ap);
    va_end(ap);
    klog_puts(req.message);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

/* Counts <name>.elf files in MODS_DIR and writes their names (comma separated) to out. */
static int
list_mods(char *out, size_t n) {
    int count = 0;
    size_t used = 0;
    DIR *d = opendir(MODS_DIR);
    if (n) out[0] = 0;
    if (!d) return 0;
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        size_t len = strlen(e->d_name);
        if (len < 5 || strcmp(e->d_name + len - 4, ".elf") != 0) continue;
        ++count;
        if (used + len + 2 < n) {
            if (used) out[used++] = ',';
            memcpy(out + used, e->d_name, len);
            used += len;
            out[used] = 0;
        }
    }
    closedir(d);
    return count;
}

/* Writes the path of the first <name>.elf in MODS_DIR into `out`; returns 1 if one was found. */
static int
first_mod_path(char *out, size_t n) {
    DIR *d = opendir(MODS_DIR);
    if (!d) {
        return 0;
    }
    int found = 0;
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        size_t len = strlen(e->d_name);
        if (len < 5 || strcmp(e->d_name + len - 4, ".elf") != 0) {
            continue;
        }
        snprintf(out, n, "%s/%s", MODS_DIR, e->d_name);
        found = 1;
        break;
    }
    closedir(d);
    return found;
}

/* Reads a whole file into a malloc'd buffer; returns the buffer (caller frees) and sets *len, or NULL. */
static uint8_t *
read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) {
        free(buf);
        return NULL;
    }
    *len = (size_t)sz;
    return buf;
}

/* Read-only import preflight: parse the first mod image and prove every undefined import it references
 * resolves against the game's loaded modules, WITHOUT mapping anything or running any code. The full
 * list (with each import's resolved address or UNRESOLVED) is written to PREFLIGHT_PATH for the user to
 * read over FTP; the loader has fs access there, unlike the game. Returns 0 if all imports resolve. */
static int
run_preflight(pid_t pid) {
    char modpath[256];
    if (!first_mod_path(modpath, sizeof(modpath))) {
        notify("shvi: preflight: no mod image in %s", MODS_DIR);
        return 2;
    }

    size_t len = 0;
    uint8_t *elf = read_file(modpath, &len);
    if (!elf) {
        notify("shvi: preflight: cannot read %s", modpath);
        return 3;
    }

    shvi_elf_image img;
    int pr = shvi_elf_parse(elf, len, &img);
    if (pr != 0) {
        notify("shvi: preflight: %s is not a mappable mod image (parse %d)", modpath, pr);
        free(elf);
        return 4;
    }

    /* Walk the relocations and collect each DISTINCT undefined import with its weak-ness. A WEAK
     * undefined symbol (e.g. the optional shvi_plugin_unload callback) is allowed to resolve to 0, so
     * it is reported but never counted as a blocking failure: only a non-weak unresolved import blocks
     * mapping. */
    enum { MAXIMP = 256 };
    static const char *names[MAXIMP];
    static int weak[MAXIMP];
    int nimp = 0;
    int total = shvi_elf_reloc_count(&img);
    for (int i = 0; i < total; i++) {
        shvi_elf_reloc r;
        if (shvi_elf_reloc_at(&img, elf, i, &r) != 0 || !r.name) {
            continue;
        }
        int seen = 0;
        for (int k = 0; k < nimp; k++) {
            if (strcmp(names[k], r.name) == 0) {
                seen = 1;
                break;
            }
        }
        if (seen || nimp >= MAXIMP) {
            continue;
        }
        names[nimp] = r.name;
        weak[nimp] = r.weak;
        ++nimp;
    }

    FILE *rep = fopen(PREFLIGHT_PATH, "w");
    if (rep) {
        fprintf(rep, "preflight for %s\n%d distinct imports\n\n", modpath, nimp);
    }

    int unresolved = 0;   /* blocking (non-weak) only */
    int weak_missing = 0; /* weak + unresolved: optional, resolves to 0 */
    for (int i = 0; i < nimp; i++) {
        intptr_t a = shvi_dlsym_game(pid, names[i]);
        const char *tag;
        if (a) {
            tag = "OK  ";
        } else if (weak[i]) {
            tag = "WEAK";
            ++weak_missing;
        } else {
            tag = "UNRESOLVED";
            ++unresolved;
            klog_printf("shvi: preflight UNRESOLVED %s\n", names[i]);
        }
        if (rep) {
            if (a) {
                fprintf(rep, "  OK          %p  %s\n", (void *)a, names[i]);
            } else {
                fprintf(rep, "  %-10s            %s\n", tag, names[i]);
            }
        }
    }
    if (rep) {
        fprintf(rep, "\n%d imports, %d blocking unresolved, %d weak-optional (->0)\n",
                nimp, unresolved, weak_missing);
        fclose(rep);
    }
    free(elf);

    notify("shvi: preflight %d imports, %d unresolved, %d weak-optional (%s)", nimp, unresolved,
           weak_missing, unresolved ? "STOP, see preflight.txt" : "clean");
    return unresolved ? 5 : 0;
}

/* Map the first mod image into the game, run its C++ static constructors (DT_INIT_ARRAY), then call
 * shvi_ps5_runtime_start from inside the game. The image sits resident and we detach. The runtime's own
 * klog banner is the proof its code ran inside GTA VI.
 *
 * With `install_hooks`, after the runtime has started it installs the in-game hooks (pad GOT swap, tick
 * call-site detour) and the control page (platforms/ps5/payload/hooks.c), so the mapped runtime is
 * actually driven by the game instead of sitting idle. Installed AFTER the start call + detach so the
 * host exists before any thunk can fire and so the install's own attach does not nest inside ours. */
static int
run_map_image(pid_t pid, int install_hooks) {
    char modpath[256];
    if (!first_mod_path(modpath, sizeof(modpath))) {
        notify("shvi: map-image: no mod image in %s", MODS_DIR);
        return 2;
    }
    size_t len = 0;
    uint8_t *elf = read_file(modpath, &len);
    if (!elf) {
        notify("shvi: map-image: cannot read %s", modpath);
        return 3;
    }
    shvi_elf_image img;
    if (shvi_elf_parse(elf, len, &img) != 0) {
        notify("shvi: map-image: %s is not a mappable image", modpath);
        free(elf);
        return 4;
    }

    shvi_mapped_image m;
    int rc = shvi_map_image(pid, elf, len, &m);
    if (rc != 0) {
        notify("shvi: map-image failed (rc %d, %d unresolved)", rc, m.nunresolved);
        free(elf);
        return 5;
    }

    uintptr_t start = shvi_image_export(&m, &img, elf, "shvi_ps5_runtime_start");
    if (!start) {
        notify("shvi: mapped at %#lx but no shvi_ps5_runtime_start export", (unsigned long)m.base);
        free(elf);
        return 6;
    }

    /* Run constructors + the runtime entry on one borrowed thread. */
    remote_ctx c;
    if (remote_begin(&c, pid)) {
        remote_end(&c);
        notify("shvi: map-image: attach for start failed");
        free(elf);
        return 7;
    }
    /* Constructors and shvi_ps5_runtime_start (host init, plugin load, the mod's setup) need far more
     * stack than the few KiB of scratch below the borrowed thread's saved rsp. The borrowed thread does
     * NOT have megabytes of spare stack below the capture point -- proven on hardware (2026-11-30): running
     * the call at c.scratch - 0x20000 faulted on the first constructor's opening `push %rbp` (sig 11, rip
     * at the push, rsp == c.scratch - 0x20000, i.e. past the mapped stack). Give the call its own mmap'd
     * 256 KiB stack instead. GTA VI has only ~3-4 MiB of mmap budget free, so this stack is unmapped once
     * the synchronous call returns, and the image is unmapped too if the run failed. */
    const size_t kCallStack = 256u << 10;
    int sok = 0;
    int64_t stk = remote_mmap(&c, kCallStack, PROT_READ | PROT_WRITE, &sok);
    if (!sok) {
        remote_munmap(&c, (int64_t)m.base, m.span);
        remote_end(&c);
        notify("shvi: map-image: no stack for the start call");
        free(elf);
        return 8;
    }
    c.stack_top = (intptr_t)(stk + (int64_t)kCallStack - 64);

    /* The ELF entry point (_start) that would initialize the SDK CRT's libc dispatch is never run on this
     * path, so bootstrap it ourselves (seed ptr_syscall + the .bss libc dispatch pointers). Without this
     * the first libc call inside a constructor or runtime_start faults through a null .bss pointer. */
    int crc = shvi_image_crt_init(pid, &m, elf, len, &c);
    if (crc != 0) {
        c.stack_top = 0; /* unmap off the scratch stack, not the call stack being freed (see below) */
        remote_munmap(&c, (int64_t)m.base, m.span);
        remote_munmap(&c, stk, kCallStack);
        remote_end(&c);
        notify("shvi: map-image: CRT libc bootstrap failed (%d)", crc);
        free(elf);
        return 9;
    }

    int irc = shvi_image_run_init(&c, &m, &img);
    int64_t rc_start = -1;
    int start_ok = 0;
    if (irc == 0) {
        /* A zeroed shvi_ps5_runtime_config (NULL paths keep defaults; to_stdout=0). Staged at c.scratch
         * (the borrowed thread's own scratch), independent of the mmap'd call stack above. */
        uint8_t cfg[32];
        memset(cfg, 0, sizeof(cfg));
        if (!kernel_proc_copyin(pid, cfg, (intptr_t)c.scratch, sizeof(cfg))) {
            rc_start = remote_call(&c, (intptr_t)start, (uint64_t)c.scratch, 0, 0, 0, 0, 0, &start_ok);
            if (!start_ok) {
                rc_start = -999;
            }
        }
    }

    /* The synchronous call has returned, so nothing references the call stack any more -- reclaim its
     * 256 KiB. Keep the image resident only when the runtime actually started; otherwise unmap the whole
     * span (we are still attached) so a failed run does not leak ~1 MiB of the game's scarce mmap budget --
     * repeated debug sends otherwise exhaust it and even the image mmap starts failing.
     *
     * Run these munmaps on the borrowed thread's OWN scratch stack, not the mmap'd call stack: unmapping
     * stk while a remote_call is using it as its stack faults on the callee's return (the call pushes the
     * int3 trampoline onto stk, which munmap then frees), so the image munmap after it never runs and the
     * image leaks. Clearing stack_top makes remote_call fall back to c.scratch - 0x200. */
    c.stack_top = 0;
    if (!start_ok) {
        remote_munmap(&c, (int64_t)m.base, m.span);
    }
    remote_munmap(&c, stk, kCallStack);
    remote_end(&c);

    /* Install the in-game hooks now that the runtime is up and we have detached (hooks.c re-attaches for
     * its own control-page mmap). Only when the runtime actually started; a failed start left nothing to
     * drive. */
    shvi_hooks_state hk;
    int hrc = 0;
    memset(&hk, 0, sizeof(hk));
    if (install_hooks && start_ok) {
        hrc = shvi_hooks_install(pid, &m, &img, elf, len, &hk);
    }
    free(elf);

    if (install_hooks) {
        notify("shvi: mapped %#lx, start -> %lld, %s; hooks rc %d, PAD %s TICK %s, ctrl@%#llx",
               (unsigned long)m.base, (long long)rc_start, start_ok ? "RESIDENT" : "unmapped",
               hrc, (hk.installed & SHVI_PROF_PAD) ? "on" : "off", hk.tick_hooked ? "on" : "off",
               (unsigned long long)hk.ctrl_addr);
    } else {
        notify("shvi: image mapped at %#lx, init %d, runtime_start -> %lld, %s (game alive?)",
               (unsigned long)m.base, irc, (long long)rc_start,
               start_ok ? "RESIDENT" : "unmapped (failed)");
    }
    /* 10 == the constructors / runtime_start faulted on the borrowed thread (the image was unmapped, so a
     * retry is clean). This is intermittent -- the hijacked game thread's state during an early cutscene
     * can make the first init_array call fault on its opening instruction, while an immediate re-map runs
     * through -- so the dispatch retries on 10. Any other non-zero is a hard error that a retry won't fix. */
    return start_ok ? 0 : 10;
}

/* Map + (optionally) hook, retrying the borrowed-thread start a few times if it faults (code 10). Each
 * run_map_image attempt cleans up its own mapping on failure, so a retry starts from a clean slate. */
static int
run_map_image_retry(pid_t pid, int install_hooks) {
    int rc = 10;
    for (int attempt = 1; attempt <= 3 && rc == 10; ++attempt) {
        if (attempt > 1) {
            notify("shvi: start faulted on the borrowed thread; retry %d/3", attempt);
        }
        rc = run_map_image(pid, install_hooks);
    }
    return rc;
}

/* Read-only reconnaissance for the tick trampoline: where does the kernel place a hinted page relative to
 * the game's low call-site, and what does the address space look like? Maps nothing resident and calls no
 * game code -- it only attaches, mmaps scratch pages (immediately freed) and reads single bytes -- so it
 * is safe to run repeatedly against a live (even already-injected) game without leaving state behind. */
static int
run_probe_tramp(pid_t pid) {
    const uint64_t PAGE = 0x4000ull;
    const uint64_t REACH = 0x78000000ull;
    uint64_t base = shvi_game_base(pid);
    if (!base) {
        notify("shvi: probe: no game base");
        return 1;
    }
    uint64_t callsite = base + SHVI_PS5_RVA_TICK_ANCHOR + 0x2B; /* the resolved tick call-site */
    klog_printf("shvi: probe: game_base %#llx, tick callsite %#llx\n",
                (unsigned long long)base, (unsigned long long)callsite);

    /* 1) Layout + copyout-reliability sweep: is a 1-byte kernel read able to tell mapped from unmapped? */
    static const uint64_t marks[] = {
        0x10000ull, 0x400000ull, 0x4000000ull, 0x10000000ull, 0x40000000ull, 0x80000000ull,
        0x100000000ull, 0x180000000ull, 0x200000000ull, 0x200100000ull, 0x208000000ull, 0x400000000ull,
    };
    for (size_t i = 0; i < sizeof(marks) / sizeof(marks[0]); ++i) {
        uint8_t b = 0;
        int rc = kernel_proc_copyout(pid, (intptr_t)marks[i], &b, 1);
        klog_printf("shvi: probe: read %#llx -> %s\n", (unsigned long long)marks[i],
                    rc ? "UNMAPPED" : "mapped");
    }

    /* 2) Hint sweep: ask the kernel for a free page at/above each hint; log where it actually lands. */
    const uint64_t below2 = callsite > 0x40000000ull ? (callsite - 0x40000000ull) & ~(PAGE - 1) : PAGE;
    const uint64_t below1 = callsite > 0x04000000ull ? (callsite - 0x04000000ull) & ~(PAGE - 1) : PAGE;
    uint64_t hints[] = {
        below2, below1, (callsite + 0x01000000ull) & ~(PAGE - 1),
        0x10000000ull, 0x30000000ull, 0x50000000ull, 0x70000000ull, 0x100000000ull,
    };
    for (size_t i = 0; i < sizeof(hints) / sizeof(hints[0]); ++i) {
        remote_ctx c;
        if (remote_begin(&c, pid)) {
            remote_end(&c);
            continue;
        }
        int ok = 0;
        int64_t got = remote_mmap_hint(&c, (int64_t)hints[i], PAGE, PROT_READ | PROT_WRITE, &ok);
        if (ok) {
            uint64_t d = (uint64_t)got > callsite ? (uint64_t)got - callsite : callsite - (uint64_t)got;
            klog_printf("shvi: probe: hint %#llx -> %#llx (dist %#llx, %s)\n", (unsigned long long)hints[i],
                        (unsigned long long)got, (unsigned long long)d, d < REACH ? "IN RANGE" : "too far");
            remote_munmap(&c, got, PAGE);
        } else {
            klog_printf("shvi: probe: hint %#llx -> mmap failed\n", (unsigned long long)hints[i]);
        }
        remote_end(&c);
    }
    notify("shvi: probe-tramp done (see klog)");
    return 0;
}

int
main(int argc, char *argv[]) {
    /* argv[1] may be a mode flag (--jit-selftest), else the process-name override. */
    const char *mode = NULL;
    int ai = 1;
    if (argc >= 2 && argv[1] && argv[1][0] == '-' && argv[1][1] == '-') {
        mode = argv[1];
        ai = 2;
    }
    const char *name = (argc > ai && argv[ai] && argv[ai][0]) ? argv[ai] : "eboot.bin";

    /* The ELF loader this payload is sent to (and Padpilot) streams the ELF with no argv, so the mode
     * flag above is unreachable that way. Build with -DSHVI_FORCE_JIT_SELFTEST for an image that runs the
     * W^X self-test unconditionally (shvi_jit_selftest.elf). */
#ifdef SHVI_FORCE_JIT_SELFTEST
    mode = "--jit-selftest";
#endif
#ifdef SHVI_FORCE_PREFLIGHT
    mode = "--preflight";
#endif
#ifdef SHVI_FORCE_MAP_IMAGE
    mode = "--map-image";
#endif
#ifdef SHVI_FORCE_RUN
    mode = "--run";
#endif
#ifdef SHVI_FORCE_PROBETRAMP
    mode = "--probe-tramp";
#endif

    pid_t pid = find_game(name);
    if (pid < 0) {
        notify("shvi: game process not found");
        return 1;
    }

    if (mode && !strcmp(mode, "--preflight")) {
        /* Read-only: prove the mod image's imports resolve against the game before any mapping. */
        return run_preflight(pid);
    }

    if (mode && !strcmp(mode, "--probe-tramp")) {
        /* Read-only: where can a tick trampoline land relative to the game's call-site? Leaves no state. */
        return run_probe_tramp(pid);
    }

    if (mode && !strcmp(mode, "--map-image")) {
        /* Map the mod image and run shvi_ps5_runtime_start inside the game (no hooks). */
        return run_map_image_retry(pid, 0);
    }

    if (mode && !strcmp(mode, "--run")) {
        /* Map + start the runtime AND install the in-game hooks (pad, tick) + control page, so the menu
         * runs driven by the game. */
        return run_map_image_retry(pid, 1);
    }

    if (mode && !strcmp(mode, "--jit-selftest")) {
        /* Prove the W^X code-mapping primitive in the game, touching no game code. */
        int64_t val = 0;
        int rc = inject_jit_selftest(pid, &val);
        if (rc)
            notify("shvi: jit selftest failed (pid %d, rc %d)", pid, rc);
        else
            notify("shvi: jit selftest OK, stub returned %#llx (expect 0x5176), game alive",
                   (long long)(unsigned long long)val);
        return rc ? 3 : 0;
    }

    /* The directory is created by us (the payload has fs access); the target
     * only opens the file. */
    mkdir("/data", 0777);
    if (mkdir(LOG_DIR, 0777) && errno != EEXIST) {
        notify("shvi: cannot create %s (errno %d)", LOG_DIR, errno);
        return 2;
    }

    char line[160];
    snprintf(line, sizeof(line), "hello from inside GTA VI pid=%d\n", pid);

    int64_t fd = -1;
    int rc = inject_write_line(pid, LOG_PATH, line, &fd);
    if (rc) {
        notify("shvi: injection failed (pid %d, rc %d)", pid, rc);
        return 3;
    }

    notify("shvi: injected into pid %d, wrote %s (fd %lld)", pid, LOG_PATH,
           (long long)fd);

    char mods[512];
    int nmods = list_mods(mods, sizeof(mods));
    if (nmods)
        notify("shvi: %d mod image(s) in %s: %s (mapping into the game: next milestone)",
               nmods, MODS_DIR, mods);
    else
        notify("shvi: no mod images in %s", MODS_DIR);
    return 0;
}
