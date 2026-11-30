/* Borrowed-thread remote execution for the injector. See inject.h.
 *
 * Technique (the well-trodden PS5/FreeBSD ptrace "pt_call" pattern):
 *   - Elevate our own ucred (authid + all caps) only around each ptrace call,
 *     exactly as the SDK's samples/test_privileges does, then restore it.
 *   - PT_ATTACH + waitpid to stop the target.
 *   - Place a one-byte breakpoint (0xCC) at the target's ELF entry; that
 *     address is already executable, so it serves as a return trampoline.
 *   - To call f(a0..a5): save GPRs, set rip=f, args in rdi..r9, push the
 *     trampoline as the return address on a 16-byte-aligned stack, continue,
 *     and wait for the SIGTRAP when the call returns into our breakpoint.
 *     rax then holds the return value. Restore the saved GPRs afterwards.
 *   - Strings (the path and the line) are staged in the target's own stack,
 *     well below rsp, which is already writable (no new mapping needed).
 *
 * NOTE: not yet run on hardware. The structure mirrors known-good homebrew
 * tools; exact libkernel module basename and symbol names are confirmed on the
 * first console run (see docs/CONSOLE.md).
 */
#include "inject.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <machine/reg.h>

#include <ps5/kernel.h>
#include <ps5/klog.h>

/* ---- privilege-swapped ptrace (from samples/test_privileges) ------------- */

static int
sys_ptrace(int request, pid_t pid, caddr_t addr, int data) {
    uint8_t privcaps[16];
    memset(privcaps, 0xff, sizeof(privcaps));
    pid_t mypid = getpid();
    uint8_t caps[16];
    uint64_t authid;
    int ret;

    if (!(authid = kernel_get_ucred_authid(mypid))) {
        return -1;
    }
    if (kernel_get_ucred_caps(mypid, caps)) {
        return -1;
    }
    if (kernel_set_ucred_authid(mypid, 0x4800000000010003l)) {
        return -1;
    }
    if (kernel_set_ucred_caps(mypid, privcaps)) {
        return -1;
    }

    ret = (int)__syscall(SYS_ptrace, request, pid, addr, data);

    kernel_set_ucred_authid(mypid, authid);
    kernel_set_ucred_caps(mypid, caps);
    return ret;
}

/* ---- target memory r/w --------------------------------------------------- */

static int
target_read(pid_t pid, intptr_t addr, void *buf, size_t len) {
    return kernel_proc_copyout(pid, addr, buf, len);
}

static int
target_write(pid_t pid, const void *buf, intptr_t addr, size_t len) {
    int prot = kernel_get_vmem_protection(pid, addr, len);
    int added = 0;
    if (prot >= 0 && !(prot & PROT_WRITE)) {
        kernel_set_vmem_protection(pid, addr, len, prot | PROT_WRITE);
        added = 1;
    }
    int rc = kernel_proc_copyin(pid, buf, addr, len);
    if (added) {
        kernel_set_vmem_protection(pid, addr, len, prot);
    }
    return rc;
}

/* ---- the remote-call engine ---------------------------------------------- */

#define SHVI_SCRATCH_OFF 0x2000   /* stage strings this far below the saved rsp */

/* remote_ctx and the engine's prototypes now live in inject.h, so imgmap.c can drive the same
 * attach / remote-call / detach pipeline instead of re-implementing ptrace. */

int
remote_begin(remote_ctx *c, pid_t pid) {
    memset(c, 0, sizeof(*c));
    c->pid = pid;

    if (sys_ptrace(PT_ATTACH, pid, 0, 0)) {
        klog_printf("shvi: PT_ATTACH failed (errno %d)\n", errno);
        return -1;
    }
    if (waitpid(pid, 0, 0) < 0) {
        klog_printf("shvi: waitpid after attach failed\n");
        sys_ptrace(PT_DETACH, pid, 0, 0);
        return -1;
    }
    c->attached = 1;

    if (sys_ptrace(PT_GETREGS, pid, (caddr_t)&c->saved, 0)) {
        klog_printf("shvi: PT_GETREGS failed\n");
        return -1;
    }

    /* Trampoline: a byte we overwrite with int3 at the ELF entry. */
    c->bp_addr = kernel_dynlib_entry_addr(pid, 0);
    if (!c->bp_addr) {
        klog_printf("shvi: no entry addr for pid %d\n", pid);
        return -1;
    }
    if (target_read(pid, c->bp_addr, &c->bp_orig, 1)) {
        klog_printf("shvi: read trampoline byte failed\n");
        return -1;
    }
    uint8_t int3 = 0xCC;
    if (target_write(pid, &int3, c->bp_addr, 1)) {
        klog_printf("shvi: set trampoline int3 failed\n");
        return -1;
    }
    c->bp_set = 1;

    c->scratch = (intptr_t)(c->saved.r_rsp - SHVI_SCRATCH_OFF);
    return 0;
}

/* Restore everything and detach. Safe to call after a partial begin. */
void
remote_end(remote_ctx *c) {
    if (c->bp_set) {
        target_write(c->pid, &c->bp_orig, c->bp_addr, 1);
    }
    if (c->attached) {
        sys_ptrace(PT_SETREGS, c->pid, (caddr_t)&c->saved, 0);
        sys_ptrace(PT_DETACH, c->pid, 0, 0);
    }
}

/* Call target function `fn` with up to 6 integer args; returns rax, or sets
 * *ok=0 on failure. */
int64_t
remote_call(remote_ctx *c, intptr_t fn,
            uint64_t a0, uint64_t a1, uint64_t a2,
            uint64_t a3, uint64_t a4, uint64_t a5, int *ok) {
    struct reg r = c->saved;
    r.r_rip = fn;
    r.r_rdi = a0;
    r.r_rsi = a1;
    r.r_rdx = a2;
    r.r_rcx = a3;
    r.r_r8  = a4;
    r.r_r9  = a5;

    /* 16-byte align, then push the trampoline as the return address so that
     * after `fn` returns we land on the int3 (SysV: rsp%16==8 on entry). */
    uint64_t sp = c->stack_top ? (uint64_t)c->stack_top : (uint64_t)(c->scratch - 0x200);
    sp &= ~(uint64_t)0xF;
    sp -= 8;
    if (target_write(c->pid, &c->bp_addr, (intptr_t)sp, 8)) {
        *ok = 0;
        return -1;
    }
    r.r_rsp = (int64_t)sp;

    if (sys_ptrace(PT_SETREGS, c->pid, (caddr_t)&r, 0)) {
        *ok = 0;
        return -1;
    }
    if (sys_ptrace(PT_CONTINUE, c->pid, (caddr_t)1, 0)) {
        *ok = 0;
        return -1;
    }
    int status = 0;
    if (waitpid(c->pid, &status, 0) < 0) {
        *ok = 0;
        return -1;
    }

    struct reg after;
    if (sys_ptrace(PT_GETREGS, c->pid, (caddr_t)&after, 0)) {
        *ok = 0;
        return -1;
    }
    /* A return lands on the int3 at bp_addr (rip = bp_addr + 1, SIGTRAP). Anything else (a fault in
     * the callee, another signal) is a failed call: rax is then garbage, not a return value. */
    if (!WIFSTOPPED(status) || WSTOPSIG(status) != SIGTRAP || after.r_rip != c->bp_addr + 1) {
        klog_printf("shvi: remote call %#lx did not return: status %#x sig %d rip %#lx rsp %#lx\n",
                    (unsigned long)fn, status, WIFSTOPPED(status) ? WSTOPSIG(status) : -1,
                    (unsigned long)after.r_rip, (unsigned long)after.r_rsp);
        /* On a fault through a null/bad function pointer the CPU has already pushed the caller's return
         * address, so [rsp] is the call site. Dump a few stack words to locate it (subtract the image
         * base from the first word that lands in the image to get the offending offset). */
        uint64_t frame[6] = {0};
        if (!target_read(c->pid, (intptr_t)after.r_rsp, frame, sizeof(frame))) {
            klog_printf("shvi: remote call fault stack @%#lx: %#lx %#lx %#lx %#lx %#lx %#lx\n",
                        (unsigned long)after.r_rsp, (unsigned long)frame[0], (unsigned long)frame[1],
                        (unsigned long)frame[2], (unsigned long)frame[3], (unsigned long)frame[4],
                        (unsigned long)frame[5]);
        }
        *ok = 0;
        return -1;
    }
    *ok = 1;
    return (int64_t)after.r_rax;
}

/* ---- libkernel symbol resolution in the target --------------------------- */

static intptr_t
resolve(pid_t pid, const char *sym) {
    static const char *mods[] = {
        "libkernel.sprx", "libkernel_sys.sprx", "libkernel_web.sprx",
        "libkernel.so",   "libkernel_sys.so",
    };
    for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
        uint32_t h;
        if (kernel_dynlib_handle(pid, mods[i], &h)) {
            continue;
        }
        intptr_t a = kernel_dynlib_dlsym(pid, h, sym);
        if (a) {
            return a;
        }
    }
    return 0;
}

intptr_t
remote_resolve(pid_t pid, const char *sym) {
    return resolve(pid, sym);
}

/* ---- remote mmap/munmap convenience (resolve in libkernel, remote-call) --- */

int64_t
remote_mmap(remote_ctx *c, size_t len, int prot, int *ok) {
    *ok = 0;
    intptr_t fn = resolve(c->pid, "mmap");
    if (!fn) {
        return -1;
    }
    int rok = 0;
    int64_t addr = remote_call(c, fn, 0, len, (uint64_t)prot,
                               MAP_ANONYMOUS | MAP_PRIVATE, (uint64_t)-1, 0, &rok);
    if (!rok || addr == -1 || addr == 0) {
        klog_printf("shvi: remote mmap(len %#zx, prot %d) -> call ok %d, addr %#llx\n", len, prot, rok,
                    (unsigned long long)addr);
        return -1;
    }
    *ok = 1;
    return addr;
}

int64_t
remote_mmap_hint(remote_ctx *c, int64_t addr, size_t len, int prot, int *ok) {
    *ok = 0;
    intptr_t fn = resolve(c->pid, "mmap");
    if (!fn) {
        return -1;
    }
    /* A non-zero `addr` with NO MAP_FIXED is an advisory hint: the kernel returns a free region at or
     * above it (never clobbering anything), so this is a safe way to ask for memory NEAR a target address
     * -- used to land a reach-extending trampoline within +/-2 GiB of a game call-site. The caller checks
     * the returned address and gives it back (remote_munmap) if it landed out of range. */
    int rok = 0;
    int64_t got = remote_call(c, fn, (uint64_t)addr, len, (uint64_t)prot,
                              MAP_ANONYMOUS | MAP_PRIVATE, (uint64_t)-1, 0, &rok);
    if (!rok || got == -1 || got == 0) {
        return -1;
    }
    *ok = 1;
    return got;
}

int64_t
remote_mmap_fixed(remote_ctx *c, int64_t addr, size_t len, int prot, int *ok) {
    *ok = 0;
    intptr_t fn = resolve(c->pid, "mmap");
    if (!fn) {
        return -1;
    }
    /* MAP_FIXED places the mapping exactly at `addr`, replacing anything already there -- so the caller
     * MUST have confirmed the range is unmapped first (kernel_get_vmem_protection < 0). Used to land a
     * reach-extending trampoline within +/-2 GiB of a game call-site, which addr=0 (kernel-chosen, placed
     * high) cannot guarantee. */
    int rok = 0;
    int64_t got = remote_call(c, fn, (uint64_t)addr, len, (uint64_t)prot,
                              MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED, (uint64_t)-1, 0, &rok);
    if (!rok || got == -1 || got == 0) {
        klog_printf("shvi: remote mmap_fixed(%#llx, len %#zx, prot %d) -> call ok %d, addr %#llx\n",
                    (unsigned long long)addr, len, prot, rok, (unsigned long long)got);
        return -1;
    }
    *ok = 1;
    return got;
}

void
remote_munmap(remote_ctx *c, int64_t addr, size_t len) {
    intptr_t fn = resolve(c->pid, "munmap");
    if (!fn) {
        return;
    }
    int rok = 0;
    remote_call(c, fn, (uint64_t)addr, len, 0, 0, 0, 0, &rok);
}

int
remote_mprotect(remote_ctx *c, int64_t addr, size_t len, int prot) {
    intptr_t fn = resolve(c->pid, "mprotect");
    if (!fn) {
        klog_printf("shvi: resolve mprotect failed\n");
        return -1;
    }
    int rok = 0;
    int64_t rc = remote_call(c, fn, (uint64_t)addr, len, (uint64_t)prot, 0, 0, 0, &rok);
    if (!rok || rc != 0) {
        klog_printf("shvi: remote mprotect(%#llx, %#zx, %d) -> call ok %d, ret %lld\n",
                    (unsigned long long)addr, len, prot, rok, (long long)rc);
        return -1;
    }
    return 0;
}

/* ---- the milestone: write a line from inside the target ------------------ */

int
inject_write_line(pid_t pid, const char *path, const char *line,
                  int64_t *out_fd) {
    remote_ctx c;
    if (remote_begin(&c, pid)) {
        remote_end(&c);
        return -1;
    }

    intptr_t fn_open  = resolve(pid, "open");
    intptr_t fn_write = resolve(pid, "write");
    intptr_t fn_close = resolve(pid, "close");
    if (!fn_open || !fn_write || !fn_close) {
        klog_printf("shvi: resolve open/write/close failed (%p/%p/%p)\n",
                    (void *)fn_open, (void *)fn_write, (void *)fn_close);
        remote_end(&c);
        return -2;
    }

    /* Stage path and line in the target stack scratch area. */
    size_t path_len = strlen(path) + 1;
    size_t line_len = strlen(line);
    intptr_t path_addr = c.scratch;
    intptr_t line_addr = c.scratch + (intptr_t)path_len + 8;
    if (target_write(pid, path, path_addr, path_len) ||
        target_write(pid, line, line_addr, line_len)) {
        klog_printf("shvi: staging strings failed\n");
        remote_end(&c);
        return -3;
    }

    int ok = 0;
    int64_t fd = remote_call(&c, fn_open, (uint64_t)path_addr,
                             O_WRONLY | O_CREAT | O_APPEND, 0666, 0, 0, 0, &ok);
    if (!ok || fd < 0) {
        klog_printf("shvi: remote open failed (ok=%d fd=%lld)\n", ok,
                    (long long)fd);
        remote_end(&c);
        return -4;
    }

    int64_t wr = remote_call(&c, fn_write, (uint64_t)fd, (uint64_t)line_addr,
                             line_len, 0, 0, 0, &ok);
    (void)wr;
    remote_call(&c, fn_close, (uint64_t)fd, 0, 0, 0, 0, 0, &ok);

    if (out_fd) {
        *out_fd = fd;
    }
    remote_end(&c);
    return 0;
}

/* ---- W^X JIT self-test: map a page, make it executable via the kernel, run a stub --------------- */

int
inject_jit_selftest(pid_t pid, int64_t *out_val) {
    remote_ctx c;
    if (remote_begin(&c, pid)) {
        remote_end(&c);
        return -1;
    }

    intptr_t fn_mmap = resolve(pid, "mmap");
    intptr_t fn_munmap = resolve(pid, "munmap");
    if (!fn_mmap) {
        klog_printf("shvi: resolve mmap failed\n");
        remote_end(&c);
        return -2;
    }

    const size_t len = 0x4000;
    int ok = 0;
    int64_t addr = remote_call(&c, fn_mmap, 0, len, PROT_READ | PROT_WRITE,
                               MAP_ANONYMOUS | MAP_PRIVATE, (uint64_t)-1, 0, &ok);
    if (!ok || addr == -1 || addr == 0) {
        klog_printf("shvi: remote mmap failed (ok=%d addr=%#llx)\n", ok, (long long)addr);
        remote_end(&c);
        return -3;
    }

    /* mov eax, 0x5176 ; ret */
    static const uint8_t stub[] = {0xB8, 0x76, 0x51, 0x00, 0x00, 0xC3};
    if (kernel_proc_copyin(pid, stub, (intptr_t)addr, sizeof(stub))) {
        klog_printf("shvi: copyin stub failed\n");
        remote_call(&c, fn_munmap, (uint64_t)addr, len, 0, 0, 0, 0, &ok);
        remote_end(&c);
        return -4;
    }

    /* Flip the page to R-X through the kernel. The W^X *syscall* (mprotect) would reject PROT_EXEC on an
     * anonymous page; writing the page-table protection from the kernel does not go through that check. */
    if (kernel_mprotect(pid, (intptr_t)addr, len, PROT_READ | PROT_EXEC)) {
        klog_printf("shvi: kernel_mprotect R-X failed\n");
        remote_call(&c, fn_munmap, (uint64_t)addr, len, 0, 0, 0, 0, &ok);
        remote_end(&c);
        return -5;
    }

    int64_t val = remote_call(&c, (intptr_t)addr, 0, 0, 0, 0, 0, 0, &ok);
    if (out_val) *out_val = val;

    if (fn_munmap) remote_call(&c, fn_munmap, (uint64_t)addr, len, 0, 0, 0, 0, &ok);
    remote_end(&c);
    return ok ? 0 : -6;
}
