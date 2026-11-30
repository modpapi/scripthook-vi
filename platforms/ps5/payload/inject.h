/* scripthook-vi-ps5 injector: borrowed-thread remote execution.
 *
 * The first milestone proves we can make the GAME execute code on our behalf.
 * PS5 enforces W^X, so mapping our OWN executable bytes into the target is a
 * JIT problem deferred to the code-mapping task. Here we instead CALL the
 * game's own already-executable functions (open/write/close) on a borrowed
 * game thread, which exercises the whole attach / save-regs / run / restore /
 * detach pipeline the later hooks will reuse.
 *
 * All functions return 0 on success, negative on failure, and never leave the
 * target stopped on the success path. They require the payload to run with
 * elevated ucred (handled internally via the authid/caps swap, per the SDK's
 * test_privileges sample).
 */
#ifndef SHVI_PS5_INJECT_H
#define SHVI_PS5_INJECT_H

#include <sys/types.h>
#include <stdint.h>
#include <stddef.h>

#include <machine/reg.h>

/* ---- the borrowed-thread remote-call engine (reused by imgmap) ----------- *
 *
 * Attach to a game thread, overwrite one byte at the ELF entry with int3 as a return trampoline, and
 * drive arbitrary already-executable calls on it by setting rip/args and continuing until the call
 * returns into the trampoline. Strings and structs are staged in the target's own stack scratch
 * (`scratch`, well below the saved rsp, which is writable). Every remote_begin pairs with remote_end,
 * which restores the saved registers and the trampoline byte and detaches — never leaving the target
 * stopped on the success path. */
typedef struct {
    pid_t      pid;
    struct reg saved;      /* GPRs to restore when done */
    intptr_t   bp_addr;    /* breakpoint / return trampoline (ELF entry) */
    uint8_t    bp_orig;    /* original byte at bp_addr */
    intptr_t   scratch;    /* writable staging area in the target stack */
    intptr_t   stack_top;  /* if set, remote calls run on this stack (a remote mmap) instead of the
                            * borrowed thread's, which has only a few KiB left below `scratch` */
    int        attached;
    int        bp_set;
} remote_ctx;

/* Attach + set the trampoline. Returns 0, or negative; on failure call remote_end to clean up. */
int remote_begin(remote_ctx *c, pid_t pid);

/* Restore registers + trampoline byte and detach. Safe after a partial/failed begin. */
void remote_end(remote_ctx *c);

/* Call `fn` with up to 6 integer args on the borrowed thread; returns rax, sets *ok (0 on failure). */
int64_t remote_call(remote_ctx *c, intptr_t fn,
                    uint64_t a0, uint64_t a1, uint64_t a2,
                    uint64_t a3, uint64_t a4, uint64_t a5, int *ok);

/* Resolve a libkernel symbol in the target (scePthreadCreate, sceKernelUsleep, ...). 0 if not found. */
intptr_t remote_resolve(pid_t pid, const char *sym);

/* Convenience: remote mmap(NULL, len, prot, MAP_ANONYMOUS|MAP_PRIVATE, -1, 0) in the target. Returns
 * the mapping address, or sets *ok=0 (and returns -1) on failure. `prot` should be RW; executable
 * pages are produced afterwards with kernel_mprotect (W^X). */
int64_t remote_mmap(remote_ctx *c, size_t len, int prot, int *ok);

/* Like remote_mmap, but passes `addr` as an advisory hint (no MAP_FIXED): the kernel returns a free region
 * at or above it, never clobbering an existing mapping. The returned address may differ from `addr` (and
 * may be far away if nothing is free near the hint), so the caller checks it and gives it back if it is
 * out of range. Used to ask for a page near a game call-site. Returns the address, or -1 with *ok=0. */
int64_t remote_mmap_hint(remote_ctx *c, int64_t addr, size_t len, int prot, int *ok);

/* Like remote_mmap, but places the mapping at exactly `addr` with MAP_FIXED. MAP_FIXED replaces whatever
 * occupies the range, so the caller MUST first confirm it is unmapped. Returns `addr`, or -1 with *ok=0. */
int64_t remote_mmap_fixed(remote_ctx *c, int64_t addr, size_t len, int prot, int *ok);

/* Convenience: remote munmap(addr, len) in the target (used to roll back a failed mapping). */
void remote_munmap(remote_ctx *c, int64_t addr, size_t len);

/* Convenience: the target calls the REAL mprotect(addr, len, prot) syscall on its own address space.
 * Unlike kernel_mprotect (which only rewrites a vm_map_entry's protection byte and never splits an
 * entry), the real syscall clips/splits the entry at [addr, addr+len) and runs pmap_protect, so a
 * per-segment protection sticks instead of clobbering the whole mapping. The syscall rejects +EXEC on
 * anonymous memory (W^X), so this is only for the non-executable segments; executable ones still use
 * kernel_mprotect. Returns 0 on success, -1 on failure (resolve/call error or a non-zero syscall ret). */
int remote_mprotect(remote_ctx *c, int64_t addr, size_t len, int prot);

/* Attach to `pid`, append `line` to `path` (creating it) from inside the
 * target by remote-calling its libkernel open/write/close, then detach.
 * On success, *out_fd receives the fd the target's open() returned (for the
 * log/notification, so repeated injections are visible). */
int inject_write_line(pid_t pid, const char *path, const char *line,
                      int64_t *out_fd);

/* W^X JIT self-test: in the target, map an anonymous page, write a tiny `return 0x5176` stub into it,
 * flip it to R-X with kernel_mprotect (a kernel page-table write, which the W^X *syscall* check cannot
 * veto), remote-call it, and return its result in *out_val (expect 0x5176). Proves the code-mapping
 * primitive the hooks rely on, without touching any game code. Returns 0 on success, negative on error;
 * never leaves the target stopped on the success path. */
int inject_jit_selftest(pid_t pid, int64_t *out_val);

#endif /* SHVI_PS5_INJECT_H */
