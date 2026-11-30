/* ScriptHook VI PS5 — game-profile resolver (loader side).
 *
 * Turns the build-specific RVAs in runtime/game_profile.h into absolute game addresses and fills the
 * shared control page the loader hands the mapped runtime. Three layers, each pure and host-tested:
 *
 *   1. Signature matching (shvi_sig_*): an IDA-style byte-pattern search over a buffer. The loader uses
 *      it to CONFIRM, before trusting the hardcoded RVAs, that the expected instruction bytes still sit
 *      at each resolved address for this game build — the "did the game update under us?" guard.
 *   2. Profile fill (shvi_profile_fill): game_base + RVA for every field. Pure arithmetic.
 *   3. Call-site resolution (shvi_profile_find_callsite): the tick detour patches a `call rel32` inside
 *      a once-per-frame native; this walks the anchor function's bytes to locate that call and recover
 *      its callee, via a reader callback so the same code runs against the ELF (tests) and game memory.
 *
 * A `shvi_reader` abstracts "give me `n` bytes at absolute address `addr`": over a flat buffer in the
 * host tests, over kernel_proc_copyout on the console. No PS5 headers here; built and tested on the host
 * (tests/ps5/profile_tests.c), the elfmap.c / detour.c model.
 */
#ifndef SHVI_PS5_PROFILE_H
#define SHVI_PS5_PROFILE_H

#include <stddef.h>
#include <stdint.h>

#include "../runtime/game_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- signature matching -------------------------------------------------------------------------- *
 * Patterns are IDA-style: space-separated hex byte pairs, with "??" (or "?") for a don't-care byte,
 * e.g. "48 8B 05 ?? ?? ?? ?? E8". Case-insensitive. */

#define SHVI_SIG_MAX 64 /* most patterns this resolver needs are a handful of bytes */

/* Parse `pat` into parallel `bytes`/`mask` arrays (mask byte 0xFF = must match, 0x00 = wildcard).
 * Returns the number of pattern bytes, or -1 on a malformed pattern / overflow of `max`. */
int shvi_sig_parse(const char *pat, uint8_t *bytes, uint8_t *mask, int max);

/* First offset in [0, len) where the `n`-byte parsed pattern matches, or -1. */
long shvi_sig_find(const uint8_t *buf, size_t len, const uint8_t *bytes, const uint8_t *mask, int n);

/* Convenience: parse `pat` then search `buf`. Returns the match offset, -1 for no match, or -2 for a
 * malformed pattern. */
long shvi_sig_scan(const uint8_t *buf, size_t len, const char *pat);

/* ---- byte reader --------------------------------------------------------------------------------- *
 * Copies `n` bytes at absolute address `addr` into `buf`. Returns 0 on success, non-zero on failure
 * (out of range / unreadable). On the console this wraps kernel_proc_copyout(pid, ...); in the tests it
 * indexes a flat buffer (with game_base 0, addr is the buffer offset). */
typedef int (*shvi_reader)(void *ctx, uint64_t addr, void *buf, size_t n);

/* ---- profile fill -------------------------------------------------------------------------------- */

/* Fill `p` from the compile-time SHVI_PS5_RVA_* macros at runtime base `game_base` (abs = base + RVA).
 * Sets `abi`/`build` from the header. Fields whose RVA is 0 (unresolved: tick_callsite, flip_hook_slot,
 * hud_movie_root, txd_store) are left 0 for a later pass to resolve. Pure. */
void shvi_profile_fill(shvi_ps5_game_profile *p, uint64_t game_base);

/* Resolve the tick call-site: walk the PLAYER_PED_ID anchor's prologue (SHVI_PS5_RVA_TICK_ANCHOR) for the
 * `call rel32` to SHVI_PS5_RVA_TICK_EXPECTED_CALLEE and write tick_callsite / tick_return into `p`. Reads
 * game bytes through `rd`. Returns 0 on success, or shvi_profile_find_callsite's error (-1 read, -2 not
 * found, -3 bad arg). Leaves the fields untouched on failure, so the tick hook is simply skipped. */
int shvi_profile_resolve_tick(shvi_ps5_game_profile *p, uint64_t game_base, shvi_reader rd, void *ctx);

/* Which subsystems the profile has every address for. OR of the flags below; a path with a missing
 * address is left inert by the runtime rather than crashing. */
enum {
    SHVI_PROF_DRAW   = 1u << 0, /* the four GFx entries + a HUD movie root */
    SHVI_PROF_PAD    = 1u << 1, /* the pad GOT slot + DISABLE_CONTROL_ACTION handler */
    SHVI_PROF_TICK   = 1u << 2, /* a resolved tick call-site + its return */
    SHVI_PROF_NOTIFY = 1u << 3  /* the HUD manager pointer + at least one notify method */
};
unsigned shvi_profile_ready(const shvi_ps5_game_profile *p);

/* ABI / build sanity. Returns 0 if `p->abi == SHVI_PS5_PROFILE_ABI` and the build matches
 * (`p->build == expect_build`, or either is 0 = "unknown, don't gate"). Non-zero: -1 ABI mismatch,
 * -2 build mismatch. */
int shvi_profile_check(const shvi_ps5_game_profile *p, uint32_t expect_build);

/* ---- build verification against the resolved addresses ------------------------------------------- *
 * Before trusting an RVA, confirm the expected instruction bytes are really there for this build. */

typedef struct {
    const char *name; /* what this address is, for diagnostics */
    uint64_t rva;     /* the RVA whose bytes we check */
    const char *sig;  /* the IDA-style pattern expected at game_base + rva */
} shvi_sig_check;

/* For each check, read SHVI_SIG_MAX bytes at `game_base + rva` through `rd` and test its signature.
 * Writes 1/0 per entry into `results` (if non-NULL): 1 matched, 0 did not (or unreadable / bad sig).
 * Returns the number matched. A caller treats fewer-than-all as "the build moved; re-resolve". */
int shvi_profile_verify(const shvi_sig_check *checks, int n, uint64_t game_base, shvi_reader rd,
                        void *ctx, int *results);

/* The built-in check set covering every hardcoded RVA the profile depends on (the tick anchor, the
 * control/frame-count natives, the GFx entry). Returns the array and writes its length to `*n`. Pass it
 * to shvi_profile_verify at install to catch a game update before patching anything. */
const shvi_sig_check *shvi_profile_default_checks(int *n);

/* ---- tick call-site resolution ------------------------------------------------------------------- *
 * Locate the `call rel32` (opcode E8) the tick detour patches, inside the once-per-frame anchor native
 * at `anchor`. Scans up to `win` bytes. If `expected_callee` is non-zero, only a call whose computed
 * absolute target equals it matches (robust against earlier/other calls in the prologue); if 0, the
 * first E8 is taken. Reads game bytes through `rd`.
 *
 * On success returns 0 and sets *out_callsite (the E8's address), *out_return (callsite + 5) and
 * *out_callee (the absolute call target = callsite + 5 + rel32). Returns -1 on a read failure, -2 if no
 * matching call is found in the window, -3 on a bad argument. */
int shvi_profile_find_callsite(uint64_t anchor, uint32_t win, uint64_t expected_callee, shvi_reader rd,
                               void *ctx, uint64_t *out_callsite, uint64_t *out_return,
                               uint64_t *out_callee);

/* ---- control page -------------------------------------------------------------------------------- */

/* Fill the shared control page the loader hands the runtime: the magic guard, the mod image base, the
 * four runtime entry-point addresses (already resolved to absolute game addresses by the loader's export
 * lookup), and the game profile (shvi_profile_fill at `game_base`). Does NOT resolve the tick call-site
 * or data globals — the loader does that with a reader after this and writes the fields in directly. */
void shvi_control_page_init(shvi_ps5_control_page *cp, uint64_t image_base, uint64_t runtime_start,
                            uint64_t runtime_frame, uint64_t runtime_pad, uint64_t runtime_draw_scaleform,
                            uint64_t game_base);

#ifdef __cplusplus
}
#endif
#endif /* SHVI_PS5_PROFILE_H */
